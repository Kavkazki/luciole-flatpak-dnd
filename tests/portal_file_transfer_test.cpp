#include "clipboard/file_payload.h"
#include "clipboard/portal_file_transfer.h"
#include "fs/gio_ptr.h"
#include "test_check.h"

#include <filesystem>
#include <gio/gio.h>
#include <print>
#include <string>
#include <vector>

namespace {
  constexpr const char* kPortalBus = "org.freedesktop.portal.Documents";
  constexpr const char* kPortalPath = "/org/freedesktop/portal/documents";
  constexpr const char* kTransferInterface = "org.freedesktop.portal.FileTransfer";

  std::vector<std::string> retrieveFiles(const std::string& key) {
    GError* error = nullptr;
    const luciole::GioPtr<GDBusConnection> bus(g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error));
    const luciole::GErrorPtr busError(error);
    if (!bus) {
      return {};
    }
    GVariantBuilder options;
    g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
    error = nullptr;
    GVariant* reply = g_dbus_connection_call_sync(
        bus.get(), kPortalBus, kPortalPath, kTransferInterface, "RetrieveFiles",
        g_variant_new("(sa{sv})", key.c_str(), &options), G_VARIANT_TYPE("(as)"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
        &error
    );
    const luciole::GErrorPtr retrieveError(error);
    std::vector<std::string> files;
    if (reply == nullptr) {
      std::println("RetrieveFiles failed: {}", retrieveError ? retrieveError->message : "unknown error");
      return files;
    }
    GVariant* list = g_variant_get_child_value(reply, 0);
    const gsize count = g_variant_n_children(list);
    for (gsize index = 0; index < count; ++index) {
      GVariant* item = g_variant_get_child_value(list, index);
      const char* path = g_variant_get_string(item, nullptr);
      if (path != nullptr) {
        files.emplace_back(path);
      }
      g_variant_unref(item);
    }
    g_variant_unref(list);
    g_variant_unref(reply);
    return files;
  }
} // namespace

int main() {
  namespace fs = std::filesystem;
  GError* error = nullptr;
  TEST_CHECK(std::string(luciole::kPortalFileTransferMime) == "application/vnd.portal.filetransfer");
  gchar* rawDir = g_dir_make_tmp("luciole-portal-test-XXXXXX", &error);
  const luciole::GErrorPtr dirError(error);
  TEST_CHECK(rawDir != nullptr);
  const fs::path dir(rawDir);
  g_free(rawDir);

  const fs::path file = dir / "payload.txt";
  const std::string content = "portal transfer payload\n";
  TEST_CHECK(g_file_set_contents(file.c_str(), content.data(), static_cast<gssize>(content.size()), nullptr));

  // Symlinks are refused before any portal contact, whether or not the portal runs here.
  const fs::path link = dir / "link.txt";
  fs::create_symlink(file, link);
  TEST_CHECK(!luciole::beginPortalTransfer({link.string()}));

  const auto key = luciole::beginPortalTransfer({file.string()});
  if (!key) {
    std::println("document portal unavailable; skipping transfer round trip");
    fs::remove_all(dir);
    return 0;
  }
  const auto files = retrieveFiles(*key);
  TEST_CHECK(files.size() == 1);
  TEST_CHECK(fs::path(files.front()).filename() == file.filename());
  gchar* exported = nullptr;
  gsize length = 0;
  TEST_CHECK(g_file_get_contents(files.front().c_str(), &exported, &length, nullptr));
  const std::string exportedContent(exported, length);
  g_free(exported);
  TEST_CHECK(exportedContent == content);
  luciole::stopPortalTransfer(*key);
  fs::remove_all(dir);
  return 0;
}
