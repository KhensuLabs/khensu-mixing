#include <khensu/ipc/HttpServiceBridge.h>
#include "HttpServiceBridgeInternal.h"
#include <khensu/ipc/generated/ApiSchema.h>

// Service JSON field names, generated from resources/api/openapi.json:
// a renamed Python field is a compile error here, not a silent 0.
namespace apif = khensu::api::fields;

namespace khensu::ipc {

khensu::Result<HttpServiceBridge::UpdateCheckResult, BridgeError>
UpdatesApi::checkForUpdates(const juce::String& currentVersion, bool force)
{
    // The service may make one network round trip (6 s fetch timeout).
    const auto query = "/updates/check?current_version=" + juce::URL::addEscapeChars(currentVersion, true) +
                       (force ? "&force=true" : "");
    const auto resp = getJson(query, objectResponse(10000));
    if (resp.is_err()) return forwardError<UpdateCheckResult>(resp);
    auto* obj = resp.value().getDynamicObject();
    if (!obj || !obj->hasProperty(apif::UpdateCheckResponse::status))
        return shapeError<UpdateCheckResult>("Invalid JSON from /updates/check");

    UpdateCheckResult r;
    r.status = obj->getProperty(apif::UpdateCheckResponse::status).toString();
    r.currentVersion = obj->getProperty(apif::UpdateCheckResponse::current_version).toString();
    const auto latest = obj->getProperty(apif::UpdateCheckResponse::latest_version);
    if (!latest.isVoid()) r.latestVersion = latest.toString();
    const auto url = obj->getProperty(apif::UpdateCheckResponse::url);
    if (!url.isVoid()) r.url = url.toString();
    const auto download = obj->getProperty(apif::UpdateCheckResponse::download_url);
    if (!download.isVoid()) r.downloadUrl = download.toString();
    const auto state = obj->getProperty(apif::UpdateCheckResponse::download_state);
    r.downloadState = state.isVoid() ? juce::String("none") : state.toString();
    const auto installer = obj->getProperty(apif::UpdateCheckResponse::installer_path);
    if (!installer.isVoid()) r.installerPath = installer.toString();
    r.fromCache = static_cast<bool>(obj->getProperty(apif::UpdateCheckResponse::from_cache));

    const auto text = [](const juce::var& v) { return v.isString() ? v.toString() : juce::String(); };
    const auto bytes = [](const juce::var& v) {
        return v.isInt() || v.isInt64() || v.isDouble() ? juce::jmax<juce::int64>(0, static_cast<juce::int64>(v))
                                                         : juce::int64{0};
    };
    r.releaseName = text(obj->getProperty(apif::UpdateCheckResponse::release_name));
    r.publishedAt = text(obj->getProperty(apif::UpdateCheckResponse::published_at));
    r.downloadSize = bytes(obj->getProperty(apif::UpdateCheckResponse::download_size));
    r.downloadVerifiable = static_cast<bool>(obj->getProperty(apif::UpdateCheckResponse::download_verifiable));
    r.downloadedBytes = bytes(obj->getProperty(apif::UpdateCheckResponse::downloaded_bytes));
    r.downloadTotal = bytes(obj->getProperty(apif::UpdateCheckResponse::download_total));
    r.downloadReason = text(obj->getProperty(apif::UpdateCheckResponse::download_reason));
    if (const auto* releases = obj->getProperty(apif::UpdateCheckResponse::changes).getArray()) {
        for (const auto& rel : *releases) {
            ReleaseChanges c;
            c.version = text(rel[apif::UpdateRelease::version]);
            if (c.version.isEmpty()) continue;
            c.name = text(rel[apif::UpdateRelease::name]);
            c.publishedAt = text(rel[apif::UpdateRelease::published_at]);
            c.summary = text(rel[apif::UpdateRelease::summary]);
            c.more = juce::jmax(0, static_cast<int>(rel[apif::UpdateRelease::more]));
            if (const auto* sections = rel[apif::UpdateRelease::sections].getArray()) {
                for (const auto& sec : *sections) {
                    ChangeSection s;
                    s.title = text(sec[apif::UpdateChangeSection::title]);
                    if (const auto* items = sec[apif::UpdateChangeSection::items].getArray())
                        for (const auto& item : *items) {
                            ChangeItem i{text(item[apif::UpdateChangeItem::lead]), text(item[apif::UpdateChangeItem::text])};
                            if (i.text.isNotEmpty()) s.items.push_back(std::move(i));
                        }
                    if (!s.items.empty()) c.sections.push_back(std::move(s));
                }
            }
            r.changes.push_back(std::move(c));
        }
    }
    return khensu::Result<UpdateCheckResult, BridgeError>::ok(r);
}

namespace {
using UpdateDownload = UpdatesApi::UpdateDownload;

khensu::Result<UpdateDownload, BridgeError> parseDownload(const khensu::Result<juce::var, BridgeError>& resp,
                                                         const char* route)
{
    if (resp.is_err()) return forwardError<UpdateDownload>(resp);
    auto* obj = resp.value().getDynamicObject();
    if (!obj || !obj->hasProperty(apif::UpdateDownloadResponse::state))
        return shapeError<UpdateDownload>(std::string("Invalid JSON from ") + route);
    const auto bytes = [obj](const char* key) {
        const auto v = obj->getProperty(key);
        return v.isInt() || v.isInt64() || v.isDouble() ? juce::jmax<juce::int64>(0, static_cast<juce::int64>(v))
                                                         : juce::int64{0};
    };
    const auto text = [obj](const char* key) {
        const auto v = obj->getProperty(key);
        return v.isString() ? v.toString() : juce::String();
    };
    UpdateDownload d;
    d.version = text(apif::UpdateDownloadResponse::version);
    d.state = text(apif::UpdateDownloadResponse::state);
    d.downloadedBytes = bytes(apif::UpdateDownloadResponse::downloaded_bytes);
    d.totalBytes = bytes(apif::UpdateDownloadResponse::total_bytes);
    d.installerPath = text(apif::UpdateDownloadResponse::installer_path);
    d.reason = text(apif::UpdateDownloadResponse::reason);
    return khensu::Result<UpdateDownload, BridgeError>::ok(d);
}

juce::var versionBody(const juce::String& version)
{
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty(apif::UpdateDownloadRequest::version, version);
    return juce::var(o.get());
}
} // namespace

khensu::Result<UpdateDownload, BridgeError> UpdatesApi::startUpdateDownload(const juce::String& version)
{
    const auto* route = khensu::api::routes::post_updates_download.path;
    // A ready installer is hashed again before it is reported (a ~140 MB read).
    return parseDownload(postJson(route, versionBody(version), objectResponse(20000)), route);
}

khensu::Result<UpdateDownload, BridgeError> UpdatesApi::updateDownloadStatus(const juce::String& version)
{
    const auto* route = khensu::api::routes::get_updates_download.path;
    return parseDownload(getJson(juce::String(route) + "?version=" + juce::URL::addEscapeChars(version, true),
                                 objectResponse(20000)),
                         route);
}

khensu::Result<UpdateDownload, BridgeError> UpdatesApi::cancelUpdateDownload(const juce::String& version)
{
    const auto* route = khensu::api::routes::post_updates_download_cancel.path;
    return parseDownload(postJson(route, versionBody(version), objectResponse(20000)), route);
}

} // namespace khensu::ipc
