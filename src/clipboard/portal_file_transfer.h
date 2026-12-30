#pragma once

#include <optional>
#include <string>
#include <vector>

namespace luciole {
  // Exports local files to the XDG document portal so sandboxed applications can read them.
  // Returns the transfer key advertised as application/vnd.portal.filetransfer, or nullopt when the
  // portal is unavailable or any path is not a regular file or directory (missing, symlink, special).
  std::optional<std::string> beginPortalTransfer(const std::vector<std::string>& paths);
  // Ends a transfer; files already retrieved by a receiver stay exported for that application.
  void stopPortalTransfer(const std::string& key);
} // namespace luciole
