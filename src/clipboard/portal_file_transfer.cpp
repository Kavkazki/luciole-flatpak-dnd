#include "clipboard/portal_file_transfer.h"

#include "fs/gio_ptr.h"

#include <algorithm>
#include <fcntl.h>
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace {
  constexpr const char* kPortalBus = "org.freedesktop.portal.Documents";
  constexpr const char* kPortalPath = "/org/freedesktop/portal/documents";
  constexpr const char* kTransferInterface = "org.freedesktop.portal.FileTransfer";
  // The session bus limits one message to 16 passed file descriptors.
  constexpr std::size_t kFilesPerMessage = 16;
  constexpr int kCallTimeoutMs = 5000;

  struct Fd {
    int value = -1;
    Fd() = default;
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() {
      if (value >= 0) {
        ::close(value);
      }
    }
  };

  // The document portal opens every exported entry without following links, so symlinks cannot be
  // exported. Special files are refused as well: the portal promises files and directories only.
  bool exportable(const std::string& path) {
    struct stat info{};
    return ::lstat(path.c_str(), &info) == 0
        && !S_ISLNK(info.st_mode)
        && (S_ISREG(info.st_mode) || S_ISDIR(info.st_mode));
  }

  // The transfer lives as long as the unique name owning it, so the shared connection must outlive
  // every call: dropping the last reference would release the name and the portal would drop the transfer.
  GDBusConnection* sessionBus() {
    static luciole::GioPtr<GDBusConnection> bus;
    if (!bus) {
      GError* error = nullptr;
      bus.reset(g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error));
      if (error != nullptr) {
        g_error_free(error);
      }
    }
    return bus.get();
  }

  void stopTransferSync(GDBusConnection* bus, const std::string& key) {
    GError* error = nullptr;
    GVariant* reply = g_dbus_connection_call_sync(
        bus, kPortalBus, kPortalPath, kTransferInterface, "StopTransfer", g_variant_new("(s)", key.c_str()), nullptr,
        G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, nullptr, &error
    );
    if (reply != nullptr) {
      g_variant_unref(reply);
    }
    if (error != nullptr) {
      g_error_free(error);
    }
  }

  void onTransferStopped(GObject* source, GAsyncResult* result, gpointer) {
    GError* error = nullptr;
    GVariant* reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (reply != nullptr) {
      g_variant_unref(reply);
    }
    if (error != nullptr) {
      g_error_free(error);
    }
  }
} // namespace

std::optional<std::string> luciole::beginPortalTransfer(const std::vector<std::string>& paths) {
  if (paths.empty() || !std::ranges::all_of(paths, exportable)) {
    return std::nullopt;
  }
  GDBusConnection* bus = sessionBus();
  if (bus == nullptr) {
    return std::nullopt;
  }
  GVariantBuilder options;
  g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
  // The receiver may read the transfer more than once; the source stops it when the drag ends.
  g_variant_builder_add(&options, "{sv}", "autostop", g_variant_new_boolean(FALSE));
  GError* error = nullptr;
  GVariant* reply = g_dbus_connection_call_sync(
      bus, kPortalBus, kPortalPath, kTransferInterface, "StartTransfer", g_variant_new("(a{sv})", &options),
      G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, nullptr, &error
  );
  const GErrorPtr startError(error);
  if (reply == nullptr) {
    return std::nullopt;
  }
  const char* rawKey = nullptr;
  g_variant_get(reply, "(&s)", &rawKey);
  std::string key = rawKey != nullptr ? rawKey : "";
  g_variant_unref(reply);
  if (key.empty()) {
    return std::nullopt;
  }
  for (std::size_t offset = 0; offset < paths.size(); offset += kFilesPerMessage) {
    const std::size_t count = std::min(kFilesPerMessage, paths.size() - offset);
    GUnixFDList* fds = g_unix_fd_list_new();
    GVariantBuilder handles;
    g_variant_builder_init(&handles, G_VARIANT_TYPE("ah"));
    bool opened = true;
    for (std::size_t index = 0; index < count; ++index) {
      Fd fd;
      fd.value = ::open(paths[offset + index].c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
      const int handle = fd.value >= 0 ? g_unix_fd_list_append(fds, fd.value, nullptr) : -1;
      if (handle < 0) {
        opened = false;
        break;
      }
      g_variant_builder_add(&handles, "h", handle);
    }
    GVariantBuilder batchOptions;
    g_variant_builder_init(&batchOptions, G_VARIANT_TYPE_VARDICT);
    GVariant* added = nullptr;
    if (opened) {
      error = nullptr;
      added = g_dbus_connection_call_with_unix_fd_list_sync(
          bus, kPortalBus, kPortalPath, kTransferInterface, "AddFiles",
          g_variant_new(
              "(s@ah@a{sv})", key.c_str(), g_variant_builder_end(&handles), g_variant_builder_end(&batchOptions)
          ),
          G_VARIANT_TYPE_UNIT, G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, fds, nullptr, nullptr, &error
      );
      const GErrorPtr addError(error);
    } else {
      g_variant_builder_clear(&handles);
      g_variant_builder_clear(&batchOptions);
    }
    g_object_unref(fds);
    if (added == nullptr) {
      stopTransferSync(bus, key);
      return std::nullopt;
    }
    g_variant_unref(added);
  }
  return key;
}

void luciole::stopPortalTransfer(const std::string& key) {
  if (key.empty()) {
    return;
  }
  GDBusConnection* bus = sessionBus();
  if (bus == nullptr) {
    return;
  }
  g_dbus_connection_call(
      bus, kPortalBus, kPortalPath, kTransferInterface, "StopTransfer", g_variant_new("(s)", key.c_str()), nullptr,
      G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, nullptr, onTransferStopped, nullptr
  );
}
