// desktop-app/Source/ui/shared/AudioArtworkLoader.h
// Lightweight, read-only native extractor for audio file cover art thumbnails
// (embedded ID3v2 APIC in MP3/WAV, FLAC METADATA_BLOCK_PICTURE, MP4/M4A covr,
// or sidecar folder cover image). Returns a null juce::Image when absent.
#pragma once
#include <JuceHeader.h>
#include "../../IBackgroundWork.h"
#include "KhensuTheme.h"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>

namespace khensu::artwork {

namespace detail {

constexpr int64_t kMaxArtworkBytes = 10 * 1024 * 1024; // 10 MB safety cap
constexpr int64_t kMaxScanBytes = 16 * 1024 * 1024;    // 16 MB header scan cap

inline uint32_t readBE32(const uint8_t* p) noexcept
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

inline uint32_t readLE32(const uint8_t* p) noexcept
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint32_t readSynchsafe32(const uint8_t* p) noexcept
{
    return ((static_cast<uint32_t>(p[0]) & 0x7Fu) << 21) | ((static_cast<uint32_t>(p[1]) & 0x7Fu) << 14) |
           ((static_cast<uint32_t>(p[2]) & 0x7Fu) << 7) | (static_cast<uint32_t>(p[3]) & 0x7Fu);
}

inline bool parseId3v2Apic(const uint8_t* data, size_t size, juce::MemoryBlock& out)
{
    if (size < 10 || std::memcmp(data, "ID3", 3) != 0) return false;
    const uint8_t verMajor = data[3];
    if (verMajor != 3 && verMajor != 4) return false;
    const uint8_t flags = data[5];
    const uint32_t tagSize = readSynchsafe32(data + 6);
    const size_t limit = std::min(size, static_cast<size_t>(10) + static_cast<size_t>(tagSize));

    size_t pos = 10;
    if ((flags & 0x40u) != 0 && pos + 4 <= limit) {
        const uint32_t extSize = (verMajor == 4) ? readSynchsafe32(data + pos) : readBE32(data + pos);
        pos += (verMajor == 4) ? static_cast<size_t>(extSize) : static_cast<size_t>(extSize) + 4;
    }

    while (pos + 10 <= limit) {
        if (data[pos] == 0) break; // padding
        const bool isApic = (std::memcmp(data + pos, "APIC", 4) == 0);
        const uint32_t frameSize = (verMajor == 4) ? readSynchsafe32(data + pos + 4) : readBE32(data + pos + 4);
        pos += 10;
        if (frameSize == 0 || pos + frameSize > limit) break;
        if (isApic && frameSize <= static_cast<uint32_t>(kMaxArtworkBytes)) {
            const uint8_t* f = data + pos;
            size_t p = 0;
            if (p >= frameSize) return false;
            const uint8_t encoding = f[p++];
            // Null-terminated MIME string (ASCII)
            while (p < frameSize && f[p] != 0)
                ++p;
            if (p >= frameSize) return false;
            ++p; // skip MIME terminator
            if (p >= frameSize) return false;
            ++p; // skip picture type byte
            // Null-terminated description (UTF-16 for encoding 1 or 2)
            if (encoding == 1 || encoding == 2) {
                while (p + 1 < frameSize && !(f[p] == 0 && f[p + 1] == 0))
                    p += 2;
                if (p + 1 >= frameSize) return false;
                p += 2;
            } else {
                while (p < frameSize && f[p] != 0)
                    ++p;
                if (p >= frameSize) return false;
                ++p;
            }
            if (p < frameSize) {
                out.replaceAll(f + p, frameSize - p);
                return true;
            }
        }
        pos += frameSize;
    }
    return false;
}

inline bool parseFlacPicture(juce::FileInputStream& in, juce::MemoryBlock& out)
{
    uint8_t magic[4]{};
    if (in.read(magic, 4) != 4 || std::memcmp(magic, "fLaC", 4) != 0) return false;
    while (!in.isExhausted()) {
        uint8_t hdr[4]{};
        if (in.read(hdr, 4) != 4) return false;
        const bool isLast = (hdr[0] & 0x80u) != 0;
        const uint8_t blockType = hdr[0] & 0x7Fu;
        const uint32_t blockLen = (static_cast<uint32_t>(hdr[1]) << 16) | (static_cast<uint32_t>(hdr[2]) << 8) |
                                  static_cast<uint32_t>(hdr[3]);
        if (blockType == 6 && blockLen >= 32 && blockLen <= static_cast<uint32_t>(kMaxArtworkBytes)) {
            juce::MemoryBlock blk(blockLen);
            if (in.read(blk.getData(), static_cast<int>(blockLen)) != static_cast<int>(blockLen)) return false;
            const auto* b = static_cast<const uint8_t*>(blk.getData());
            size_t p = 4; // skip picture type
            if (p + 4 > blockLen) return false;
            const uint32_t mimeLen = readBE32(b + p);
            p += 4 + mimeLen;
            if (p + 4 > blockLen) return false;
            const uint32_t descLen = readBE32(b + p);
            p += 4 + descLen + 16; // width, height, depth, colors (4x4)
            if (p + 4 > blockLen) return false;
            const uint32_t imgLen = readBE32(b + p);
            p += 4;
            if (imgLen > 0 && p + imgLen <= blockLen) {
                out.replaceAll(b + p, imgLen);
                return true;
            }
            return false;
        }
        if (!in.setPosition(in.getPosition() + blockLen)) return false;
        if (isLast) break;
    }
    return false;
}

inline bool parseMp4Covr(juce::FileInputStream& in, int64_t endPos, juce::MemoryBlock& out, int depth = 0)
{
    if (depth > 8) return false;
    while (in.getPosition() + 8 <= endPos) {
        const int64_t atomStart = in.getPosition();
        uint8_t hdr[8]{};
        if (in.read(hdr, 8) != 8) return false;
        int64_t atomSize = readBE32(hdr);
        int64_t hdrSize = 8;
        if (atomSize == 1) {
            uint8_t ext[8]{};
            if (in.read(ext, 8) != 8) return false;
            atomSize = (static_cast<int64_t>(readBE32(ext)) << 32) | readBE32(ext + 4);
            hdrSize = 16;
        } else if (atomSize == 0) {
            atomSize = endPos - atomStart;
        }
        if (atomSize < hdrSize || atomStart + atomSize > endPos) return false;
        const int64_t atomEnd = atomStart + atomSize;
        const char* type = reinterpret_cast<const char*>(hdr + 4);

        if (std::memcmp(type, "data", 4) == 0 && depth > 0) {
            const int64_t payload = atomSize - hdrSize;
            if (payload > 8 && payload <= kMaxArtworkBytes) {
                if (!in.setPosition(atomStart + hdrSize + 8)) return false; // skip type/locale header
                const size_t imgBytes = static_cast<size_t>(payload - 8);
                out.setSize(imgBytes);
                return in.read(out.getData(), static_cast<int>(imgBytes)) == static_cast<int>(imgBytes);
            }
            return false;
        }
        const bool isContainer = std::memcmp(type, "moov", 4) == 0 || std::memcmp(type, "udta", 4) == 0 ||
                                 std::memcmp(type, "ilst", 4) == 0 || std::memcmp(type, "covr", 4) == 0;
        const bool isMeta = std::memcmp(type, "meta", 4) == 0;
        if (isContainer || isMeta) {
            if (isMeta && !in.setPosition(atomStart + hdrSize + 4)) return false; // full-box version/flags
            if (parseMp4Covr(in, atomEnd, out, depth + 1)) return true;
        }
        if (!in.setPosition(atomEnd)) return false;
    }
    return false;
}

inline bool parseWavId3(juce::FileInputStream& in, int64_t fileLen, juce::MemoryBlock& out)
{
    uint8_t riff[12]{};
    if (in.read(riff, 12) != 12 || std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0)
        return false;
    while (in.getPosition() + 8 <= fileLen) {
        uint8_t ch[8]{};
        if (in.read(ch, 8) != 8) return false;
        const uint32_t sz = readLE32(ch + 4);
        const int64_t nextPos = in.getPosition() + sz + (sz & 1u);
        if (std::memcmp(ch, "id3 ", 4) == 0 || std::memcmp(ch, "ID3 ", 4) == 0) {
            if (sz >= 10 && sz <= static_cast<uint32_t>(kMaxScanBytes)) {
                juce::MemoryBlock id3(sz);
                if (in.read(id3.getData(), static_cast<int>(sz)) == static_cast<int>(sz))
                    return parseId3v2Apic(static_cast<const uint8_t*>(id3.getData()), sz, out);
            }
            return false;
        }
        if (nextPos <= in.getPosition() || nextPos > fileLen) break;
        if (!in.setPosition(nextPos)) break;
    }
    return false;
}

} // namespace detail

/// Extracts raw embedded image bytes (JPEG/PNG) from MP3, FLAC, M4A/MP4, or WAV.
inline bool extractEmbeddedArtworkBytes(const juce::File& audioFile, juce::MemoryBlock& outBytes)
{
    if (!audioFile.existsAsFile()) return false;
    juce::FileInputStream in(audioFile);
    if (!in.openedOk()) return false;
    const int64_t totalLen = in.getTotalLength();
    if (totalLen < 12) return false;

    uint8_t head[12]{};
    if (in.read(head, 12) != 12) return false;
    in.setPosition(0);

    // ID3v2 header at start of file (MP3, etc.)
    if (std::memcmp(head, "ID3", 3) == 0) {
        const uint32_t tagSize = detail::readSynchsafe32(head + 6);
        const size_t toRead = static_cast<size_t>(
            std::min<int64_t>(totalLen, std::min<int64_t>(detail::kMaxScanBytes, int64_t(10) + tagSize)));
        juce::MemoryBlock buf(toRead);
        if (in.read(buf.getData(), static_cast<int>(toRead)) == static_cast<int>(toRead))
            return detail::parseId3v2Apic(static_cast<const uint8_t*>(buf.getData()), toRead, outBytes);
        return false;
    }
    // FLAC
    if (std::memcmp(head, "fLaC", 4) == 0) return detail::parseFlacPicture(in, outBytes);
    // MP4 / M4A
    if (std::memcmp(head + 4, "ftyp", 4) == 0) return detail::parseMp4Covr(in, totalLen, outBytes);
    // WAV with id3 chunk
    if (std::memcmp(head, "RIFF", 4) == 0 && std::memcmp(head + 8, "WAVE", 4) == 0)
        return detail::parseWavId3(in, totalLen, outBytes);

    return false;
}

/// Looks for a conventional cover art image file in the audio file's parent folder.
inline juce::File findFolderCoverImage(const juce::File& audioFile)
{
    const auto dir = audioFile.getParentDirectory();
    if (!dir.isDirectory()) return {};
    static constexpr const char* kStems[] = {"cover", "folder", "front", "artwork", "art", "album"};
    static constexpr const char* kExts[] = {".jpg", ".jpeg", ".png"};
    for (const char* stem : kStems) {
        for (const char* ext : kExts) {
            const auto candidate = dir.getChildFile(juce::String(stem) + ext);
            if (candidate.existsAsFile() && candidate.getSize() > 0 && candidate.getSize() <= detail::kMaxArtworkBytes)
                return candidate;
        }
    }
    return {};
}

/// Loads a scaled-down thumbnail (maxPx on the longest side) from embedded
/// cover art or a sidecar folder cover image. Returns a null image when none
/// exists. Reads and decodes files: call it through ThumbnailLoader, never on
/// the message thread. The result is a software image, so the rescale needs
/// no Direct2D context on the worker.
inline juce::Image loadAudioThumbnail(const juce::File& audioFile, int maxPx = 128)
{
    juce::Image img;
    juce::MemoryBlock embedded;
    if (extractEmbeddedArtworkBytes(audioFile, embedded) && embedded.getSize() > 0) {
        img = juce::ImageFileFormat::loadFrom(embedded.getData(), embedded.getSize());
    }
    if (!img.isValid()) {
        const auto cover = findFolderCoverImage(audioFile);
        if (cover.existsAsFile()) img = juce::ImageFileFormat::loadFrom(cover);
    }
    if (!img.isValid()) return {};

    const int w = img.getWidth();
    const int h = img.getHeight();
    img = juce::SoftwareImageType().convert(img);
    if (w <= maxPx && h <= maxPx) return img;
    const float scale = static_cast<float>(maxPx) / static_cast<float>(std::max(w, h));
    const int tw = std::max(1, static_cast<int>(std::lround(w * scale)));
    const int th = std::max(1, static_cast<int>(std::lround(h * scale)));
    return img.rescaled(tw, th, juce::Graphics::highResamplingQuality);
}

/// The thumbnails of the files a component shows, loaded on the background
/// pool (a cover can be megabytes, and a cloud-synced file is downloaded on
/// first read). `onChange` runs on the message thread per loaded file.
// THREAD_CONTEXT(UIThread)
class ThumbnailLoader {
  public:
    ThumbnailLoader(IBackgroundWork& work, int maxPx) : work_(work), maxPx_(maxPx) {}
    ~ThumbnailLoader() { abandon(); }

    std::function<void()> onChange;

    /// Shows `paths`: keeps what is loaded, drops the rest, loads what is new.
    void setFiles(const juce::StringArray& paths)
    {
        if (paths == paths_) return;
        paths_ = paths;
        abandon();
        for (auto it = loaded_.begin(); it != loaded_.end();)
            it = paths_.contains(it->first) ? std::next(it) : loaded_.erase(it);
        juce::StringArray missing;
        for (const auto& path : paths_)
            if (path.isNotEmpty() && loaded_.find(path) == loaded_.end()) missing.addIfNotAlreadyThere(path);
        if (missing.isEmpty()) return;
        request_ = std::make_shared<std::atomic<bool>>(true);
        work_.runInBackground([this, wanted = request_, missing, maxPx = maxPx_] {
            for (const auto& path : missing) {
                if (!wanted->load()) return;
                const auto image = loadAudioThumbnail(juce::File(path), maxPx);
                // `this` is touched only while still wanted: abandon() (also
                // run by the destructor) is a message-thread call, like this.
                juce::MessageManager::callAsync([this, wanted, path, image] {
                    if (!wanted->load()) return;
                    loaded_[path] = image;
                    if (image.isValid() && onChange) onChange();
                });
            }
        });
    }

    /// Null until it is loaded, and for a file without cover art.
    juce::Image get(const juce::String& path) const
    {
        const auto it = loaded_.find(path);
        return it != loaded_.end() ? it->second : juce::Image();
    }

  private:
    void abandon()
    {
        if (request_ != nullptr) request_->store(false);
    }

    IBackgroundWork& work_;
    const int maxPx_;
    juce::StringArray paths_;
    std::map<juce::String, juce::Image> loaded_;
    std::shared_ptr<std::atomic<bool>> request_; ///< true while the running load is wanted

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ThumbnailLoader)
};

/// Draws a rounded-corner square/rect cover-art thumbnail with a subtle border.
inline void paintRoundedThumbnail(juce::Graphics& g, const juce::Image& img, juce::Rectangle<float> bounds,
                                  float radius = KhensuTheme::radiusInset)
{
    if (!img.isValid() || bounds.isEmpty()) return;
    juce::Graphics::ScopedSaveState state(g);
    juce::Path clip;
    clip.addRoundedRectangle(bounds, radius);
    g.reduceClipRegion(clip);
    g.drawImageWithin(img, static_cast<int>(std::floor(bounds.getX())), static_cast<int>(std::floor(bounds.getY())),
                      static_cast<int>(std::ceil(bounds.getWidth())), static_cast<int>(std::ceil(bounds.getHeight())),
                      juce::RectanglePlacement::centred | juce::RectanglePlacement::fillDestination);
    g.setColour(KhensuTheme::borderSubtle);
    g.drawRoundedRectangle(bounds.reduced(0.5f), radius, 1.0f);
}

} // namespace khensu::artwork
