// tests/ui/AudioArtworkLoaderTest.cpp
#include <catch2/catch_test_macros.hpp>
#include "../../desktop-app/Source/ui/shared/AudioArtworkLoader.h"
#include "../../desktop-app/Source/ui/SessionIntake/IntakeQueueList.h"
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

namespace {

juce::MemoryBlock makeTestPngBytes(int width, int height)
{
    juce::Image img(juce::Image::ARGB, width, height, true);
    juce::Graphics g(img);
    g.fillAll(juce::Colour(0xff22aa88));
    juce::MemoryOutputStream out;
    juce::PNGImageFormat png;
    png.writeImageToStream(img, out);
    return out.getMemoryBlock();
}

void writeBE32(juce::MemoryOutputStream& out, uint32_t v)
{
    out.writeByte(static_cast<char>((v >> 24) & 0xFFu));
    out.writeByte(static_cast<char>((v >> 16) & 0xFFu));
    out.writeByte(static_cast<char>((v >> 8) & 0xFFu));
    out.writeByte(static_cast<char>(v & 0xFFu));
}

void writeSynchsafe32(juce::MemoryOutputStream& out, uint32_t v)
{
    out.writeByte(static_cast<char>((v >> 21) & 0x7Fu));
    out.writeByte(static_cast<char>((v >> 14) & 0x7Fu));
    out.writeByte(static_cast<char>((v >> 7) & 0x7Fu));
    out.writeByte(static_cast<char>(v & 0x7Fu));
}

/// Holds the background jobs until the test runs them on another thread.
struct DeferredWork final : khensu::IBackgroundWork {
    void runInBackground(std::function<void()> job) override { jobs.push_back(std::move(job)); }
    void runLongInBackground(std::function<void()> job) override { jobs.push_back(std::move(job)); }
    uint64_t sessionEpoch() const noexcept override { return 0; }
    bool isShuttingDown() const noexcept override { return false; }

    void runJobsThenPump()
    {
        for (auto& job : std::exchange(jobs, {})) std::thread(job).join();
        pump();
    }
    static void pump() { juce::MessageManager::getInstance()->runDispatchLoopUntil(30); }
    std::vector<std::function<void()>> jobs;
};

/// `count` wav files, each in a folder with its own cover.
std::vector<juce::String> makeCoveredFiles(const juce::File& root, int count)
{
    std::vector<juce::String> paths;
    const auto png = makeTestPngBytes(160, 160);
    for (int i = 0; i < count; ++i) {
        const auto dir = root.getChildFile("album" + juce::String(i));
        REQUIRE(dir.createDirectory());
        REQUIRE(dir.getChildFile("cover.png").replaceWithData(png.getData(), png.getSize()));
        const auto wav = dir.getChildFile("mix.wav");
        REQUIRE(wav.replaceWithData("RIFF\x04\x00\x00\x00WAVE", 12));
        paths.push_back(wav.getFullPathName());
    }
    return paths;
}

} // namespace

TEST_CASE("Cover art is loaded in the background, and only what is still shown arrives", "[artwork][ui]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    const auto root = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("khensu_thumbs_" + juce::Uuid().toString());
    const auto files = makeCoveredFiles(root, 2);
    DeferredWork work;
    auto loader = std::make_unique<khensu::artwork::ThumbnailLoader>(work, 64);
    int changes = 0;
    loader->onChange = [&] { ++changes; };

    loader->setFiles({files[0]});
    REQUIRE(work.jobs.size() == 1); // nothing was read on this thread
    CHECK_FALSE(loader->get(files[0]).isValid());

    SECTION("the file it was asked for")
    {
        work.runJobsThenPump();
        CHECK(loader->get(files[0]).getWidth() == 64);
        CHECK(changes == 1);
        loader->setFiles({files[0]}); // the same file again loads nothing
        loader->setFiles({files[0], files[1]});
        CHECK(work.jobs.size() == 1);
        CHECK(loader->get(files[0]).isValid());
    }
    SECTION("another file was chosen meanwhile")
    {
        loader->setFiles({files[1]});
        work.runJobsThenPump();
        CHECK_FALSE(loader->get(files[0]).isValid());
        CHECK(loader->get(files[1]).isValid());
        CHECK(changes == 1);
    }
    SECTION("the screen closed while the image was on its way")
    {
        for (auto& job : std::exchange(work.jobs, {})) std::thread(job).join();
        loader.reset();
        DeferredWork::pump();
        CHECK(changes == 0);
    }
    root.deleteRecursively();
}

TEST_CASE("The intake queue shows each file's cover art", "[artwork][ui]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    const auto root = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("khensu_queue_" + juce::Uuid().toString());
    DeferredWork work;
    khensu::IntakeQueueList queue(work);
    queue.setBounds(0, 0, 500, 200);
    std::vector<khensu::AudioFileRef> refs;
    for (const auto& path : makeCoveredFiles(root, 2)) {
        khensu::AudioFileRef ref;
        ref.path = path.toStdString();
        ref.format = "wav";
        refs.push_back(ref);
    }
    queue.setFiles(refs);
    CHECK_FALSE(queue.getThumbnail(0).isValid());
    work.runJobsThenPump();
    CHECK(queue.getThumbnail(0).isValid());
    CHECK(queue.getThumbnail(1).isValid());
    std::swap(refs[0], refs[1]);
    queue.setFilesAndPreserveStatus(refs); // a reorder reloads nothing
    CHECK(work.jobs.empty());
    CHECK(queue.getThumbnail(0).isValid());
    root.deleteRecursively();
}

TEST_CASE("AudioArtworkLoader extracts embedded and folder cover art thumbnails", "[artwork][ui]")
{
    const auto tempRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("khensu_artwork_test_" + juce::Uuid().toString());
    REQUIRE(tempRoot.createDirectory());
    const auto png = makeTestPngBytes(160, 160);

    SECTION("ID3v2.3 APIC frame in MP3 is decoded and rescaled")
    {
        juce::MemoryOutputStream apic;
        apic.writeByte(0); // ISO-8859-1
        apic.write("image/png", 10); // includes NUL
        apic.writeByte(3); // front cover
        apic.writeByte(0); // empty description NUL
        apic.write(png.getData(), png.getSize());

        const auto apicBytes = apic.getMemoryBlock();
        const uint32_t tagSize = 10u + static_cast<uint32_t>(apicBytes.getSize());

        juce::MemoryOutputStream mp3;
        mp3.write("ID3", 3);
        mp3.writeByte(3); // v2.3
        mp3.writeByte(0);
        mp3.writeByte(0);
        writeSynchsafe32(mp3, tagSize);
        mp3.write("APIC", 4);
        writeBE32(mp3, static_cast<uint32_t>(apicBytes.getSize()));
        mp3.writeByte(0);
        mp3.writeByte(0);
        mp3.write(apicBytes.getData(), apicBytes.getSize());

        const auto f = tempRoot.getChildFile("track.mp3");
        REQUIRE(f.replaceWithData(mp3.getData(), mp3.getDataSize()));

        const auto thumb = khensu::artwork::loadAudioThumbnail(f, 64);
        REQUIRE(thumb.isValid());
        CHECK(thumb.getWidth() == 64);
        CHECK(thumb.getHeight() == 64);
    }

    SECTION("FLAC METADATA_BLOCK_PICTURE is decoded")
    {
        juce::MemoryOutputStream pic;
        writeBE32(pic, 3); // front cover
        writeBE32(pic, 9);
        pic.write("image/png", 9);
        writeBE32(pic, 0); // empty description
        writeBE32(pic, 160);
        writeBE32(pic, 160);
        writeBE32(pic, 32);
        writeBE32(pic, 0);
        writeBE32(pic, static_cast<uint32_t>(png.getSize()));
        pic.write(png.getData(), png.getSize());

        const auto picBytes = pic.getMemoryBlock();
        const uint32_t blkLen = static_cast<uint32_t>(picBytes.getSize());

        juce::MemoryOutputStream flac;
        flac.write("fLaC", 4);
        flac.writeByte(static_cast<char>(0x80u | 6u)); // last block + PICTURE
        flac.writeByte(static_cast<char>((blkLen >> 16) & 0xFFu));
        flac.writeByte(static_cast<char>((blkLen >> 8) & 0xFFu));
        flac.writeByte(static_cast<char>(blkLen & 0xFFu));
        flac.write(picBytes.getData(), picBytes.getSize());

        const auto f = tempRoot.getChildFile("track.flac");
        REQUIRE(f.replaceWithData(flac.getData(), flac.getDataSize()));

        const auto thumb = khensu::artwork::loadAudioThumbnail(f, 80);
        REQUIRE(thumb.isValid());
        CHECK(thumb.getWidth() == 80);
    }

    SECTION("Sidecar cover.png fallback works, and plain audio without art returns null")
    {
        const auto noArtDir = tempRoot.getChildFile("no_art");
        REQUIRE(noArtDir.createDirectory());
        const auto plainWav = noArtDir.getChildFile("plain.wav");
        REQUIRE(plainWav.replaceWithData("RIFF\x04\x00\x00\x00WAVE", 12));
        CHECK_FALSE(khensu::artwork::loadAudioThumbnail(plainWav, 64).isValid());

        const auto coverDir = tempRoot.getChildFile("with_cover");
        REQUIRE(coverDir.createDirectory());
        const auto wav = coverDir.getChildFile("mix.wav");
        REQUIRE(wav.replaceWithData("RIFF\x04\x00\x00\x00WAVE", 12));
        REQUIRE(coverDir.getChildFile("cover.png").replaceWithData(png.getData(), png.getSize()));
        CHECK(khensu::artwork::loadAudioThumbnail(wav, 64).isValid());
    }

    tempRoot.deleteRecursively();
}

TEST_CASE("The intake queue keeps each status with its file after a reorder or a removal", "[intake][ui]")
{
    using Status = khensu::IntakeQueueList::Status;
    juce::ScopedJuceInitialiser_GUI juceInit;
    DeferredWork work;
    khensu::IntakeQueueList queue(work);
    auto file = [](const char* path) {
        khensu::AudioFileRef f;
        f.path = path;
        return f;
    };
    const auto a = file("a.wav"), b = file("b.wav"), c = file("c.wav");
    queue.setFiles({a, b, c});
    queue.setStatus(0, Status::Done);
    queue.setStatus(1, Status::Analyzing);
    queue.setStatus(2, Status::Failed);

    SECTION("reorder")
    {
        queue.setFilesAndPreserveStatus({c, a, b});
        CHECK(queue.getStatus(0) == Status::Failed);
        CHECK(queue.getStatus(1) == Status::Done);
        CHECK(queue.getStatus(2) == Status::Analyzing);
    }
    SECTION("removal, and a file that is new")
    {
        queue.setFilesAndPreserveStatus({b, file("d.wav"), c});
        REQUIRE(queue.getNumFiles() == 3);
        CHECK(queue.getStatus(0) == Status::Analyzing);
        CHECK(queue.getStatus(1) == Status::Pending);
        CHECK(queue.getStatus(2) == Status::Failed);
    }
}
