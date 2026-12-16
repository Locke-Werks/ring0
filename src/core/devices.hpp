// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// Plug and Play devices through CfgMgr32 for reading and SetupAPI/newdev for
// changing them: the device tree with phantoms, every DEVPKEY property, assigned
// resources, the driver stack with filters, the files a driver installed, driver
// store packages, and live arrival and removal.

namespace ring0::dev {

using Error = std::wstring;
// The bool is "a restart is needed to finish".
using Change = std::expected<bool, Error>;

struct Device {
    std::wstring id;               // device instance id
    std::wstring parent;
    std::wstring name;             // friendly name, else description, else id
    std::wstring description;
    std::wstring class_name;
    std::wstring class_guid;
    std::wstring manufacturer;
    std::wstring location;
    std::wstring enumerator;
    std::wstring service;          // function driver service
    std::wstring driver_version;
    std::wstring driver_date;
    std::wstring driver_provider;
    std::wstring inf;              // "oem12.inf" or an in-box name
    std::vector<std::wstring> hardware_ids;
    std::uint32_t status = 0;      // DN_* bits, 0 when not present
    std::uint32_t problem = 0;     // CM_PROB_*
    std::uint32_t problem_status = 0;   // NTSTATUS the driver reported, when it did
    std::uint64_t last_arrival = 0;     // FILETIME
    std::uint64_t last_removal = 0;
    bool present = false;
    bool hidden = false;           // DN_NO_SHOW_IN_DM
};

// Every device the configuration manager knows, phantoms included when asked.
// Tens of milliseconds for a few hundred devices; call from a worker.
std::expected<std::vector<Device>, Error> enumerate(bool include_phantoms);

struct Property {
    std::wstring name;             // "Device_FriendlyName", or "{fmtid} pid" when unnamed
    std::wstring category;         // "device", "driver", "class", "pci", ...
    std::wstring value;
    std::uint32_t type = 0;        // DEVPROPTYPE
};
std::expected<std::vector<Property>, Error> properties(std::wstring_view id);

struct Resource {
    std::wstring kind;
    std::wstring text;
    bool boot = false;             // from the boot configuration, not an allocation
};
std::expected<std::vector<Resource>, Error> resources(std::wstring_view id);

struct StackEntry {
    std::wstring service;
    std::wstring role;             // "upper filter", "class upper filter", "function", "lower filter", ...
    std::wstring image;            // driver file, resolved from the service ImagePath
    std::uint32_t start = 0xffffffff;   // SERVICE_*_START, 0xffffffff when the service is missing
};
struct Stack {
    std::vector<StackEntry> drivers;     // top to bottom
    std::vector<std::wstring> live;      // \Driver\... objects attached now, top to bottom
};
std::expected<Stack, Error> driver_stack(std::wstring_view id);

struct DriverInfo {
    std::wstring description;
    std::wstring provider;
    std::wstring manufacturer;
    std::wstring version;
    std::wstring date;
    std::wstring inf_path;
    std::wstring section;
    std::vector<std::wstring> files;     // every file the installed driver puts on disk
};
// Replays the installed driver's file queue without committing it. Can take a
// few hundred milliseconds for drivers with co-installers.
std::expected<DriverInfo, Error> installed_driver(std::wstring_view id);

struct Package {
    std::wstring inf;              // published name, "oem12.inf"
    std::wstring original;         // name it was shipped as
    std::wstring provider;
    std::wstring class_name;
    std::wstring version;
    std::wstring date;
    std::wstring catalog;          // full path of the signed catalog in the store, when found
    std::wstring store_path;       // the package folder in FileRepository
};
std::expected<std::vector<Package>, Error> driver_store();

Change set_enabled(std::wstring_view id, bool enabled);
// Removes the device node. With `delete_package`, also removes its oem*.inf from
// the store; that step is refused while another device still uses the package.
Change uninstall(std::wstring_view id, bool delete_package);
Change scan_for_changes();
// `path` is an .inf file or a folder searched recursively; the best match for the
// device among those packages is installed.
Change update_driver(std::wstring_view id, std::wstring_view path);
Change rollback(std::wstring_view id);
Change remove_package(std::wstring_view inf, bool force);

// Live arrival, removal and start of any device instance. The callback runs on a
// system thread; keep it short and hand off.
class Watcher {
public:
    enum class Kind { Arrived, Started, Removed };
    using Callback = std::function<void(Kind, std::wstring id)>;
    explicit Watcher(Callback cb);
    ~Watcher();
    Watcher(const Watcher&) = delete;
    Watcher& operator=(const Watcher&) = delete;
    bool active() const { return handle_ != nullptr; }

    struct Shared;

private:
    void* handle_ = nullptr;
    std::shared_ptr<Shared> shared_;
};

} // namespace ring0::dev
