// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/devices.hpp"

#include "core/devices_parse.hpp"
#include "core/elevate.hpp"

#include <windows.h>
#include <initguid.h>
#include <devpkey.h>
#include <pciprop.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <newdev.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <map>
#include <mutex>
#include <system_error>

#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "newdev.lib")

namespace ring0::dev {
namespace {

std::wstring system_message(DWORD code)
{
    wchar_t* buf = nullptr;
    const DWORD n = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::wstring msg;
    if (n && buf) {
        msg.assign(buf, n);
        while (!msg.empty() && (msg.back() == L'\r' || msg.back() == L'\n' || msg.back() == L' ' || msg.back() == L'.'))
            msg.pop_back();
    }
    if (buf) LocalFree(buf);
    // SetupAPI errors live in the 0xE000xxxx range and carry no system text.
    if (msg.empty()) msg = std::format(L"error 0x{:08x}", code);
    return msg;
}

std::unexpected<Error> fail(std::wstring_view what, DWORD code)
{
    return std::unexpected(std::format(L"{}: {}", what, system_message(code)));
}
std::unexpected<Error> fail_last(std::wstring_view what) { return fail(what, GetLastError()); }
std::unexpected<Error> fail_cr(std::wstring_view what, CONFIGRET cr)
{
    return fail(what, CM_MapCrToWin32Err(cr, ERROR_GEN_FAILURE));
}

std::expected<void, Error> need_admin()
{
    if (elevate::is_elevated()) return {};
    return std::unexpected(Error(L"needs administrator rights; ring0 is running unelevated"));
}

std::expected<DEVINST, Error> locate(std::wstring_view id)
{
    std::wstring s(id);
    DEVINST dn = 0;
    const CONFIGRET cr = CM_Locate_DevNodeW(&dn, s.data(), CM_LOCATE_DEVNODE_PHANTOM);
    if (cr != CR_SUCCESS) return fail_cr(L"cannot find the device", cr);
    return dn;
}

bool get_prop(DEVINST dn, const DEVPROPKEY& key, DEVPROPTYPE& type, std::vector<std::uint8_t>& buf)
{
    ULONG size = 0;
    type = 0;
    CONFIGRET cr = CM_Get_DevNode_PropertyW(dn, &key, &type, nullptr, &size, 0);
    if (cr != CR_BUFFER_SMALL || size == 0) return false;
    buf.resize(size);
    cr = CM_Get_DevNode_PropertyW(dn, &key, &type, buf.data(), &size, 0);
    if (cr != CR_SUCCESS) return false;
    buf.resize(size);
    return true;
}

std::wstring prop_string(DEVINST dn, const DEVPROPKEY& key)
{
    DEVPROPTYPE t;
    std::vector<std::uint8_t> b;
    if (!get_prop(dn, key, t, b) || (t != DEVPROP_TYPE_STRING && t != DEVPROP_TYPE_STRING_INDIRECT)) return {};
    std::wstring s(reinterpret_cast<const wchar_t*>(b.data()), b.size() / sizeof(wchar_t));
    while (!s.empty() && s.back() == L'\0') s.pop_back();
    return s;
}

std::vector<std::wstring> prop_list(DEVINST dn, const DEVPROPKEY& key)
{
    DEVPROPTYPE t;
    std::vector<std::uint8_t> b;
    if (!get_prop(dn, key, t, b) || t != DEVPROP_TYPE_STRING_LIST) return {};
    return split_multi(reinterpret_cast<const wchar_t*>(b.data()), b.size() / sizeof(wchar_t));
}

template <class T>
T prop_pod(DEVINST dn, const DEVPROPKEY& key, T fallback = {})
{
    DEVPROPTYPE t;
    std::vector<std::uint8_t> b;
    T v = fallback;
    if (get_prop(dn, key, t, b)) read_pod(b.data(), b.size(), v);
    return v;
}

std::wstring guid_prop(DEVINST dn, const DEVPROPKEY& key)
{
    DEVPROPTYPE t;
    std::vector<std::uint8_t> b;
    GUID g{};
    if (!get_prop(dn, key, t, b) || t != DEVPROP_TYPE_GUID || !read_pod(b.data(), b.size(), g)) return {};
    return guid_text(g);
}

std::vector<std::wstring> class_filters(const GUID& cls, const DEVPROPKEY& key)
{
    ULONG size = 0;
    DEVPROPTYPE t = 0;
    CONFIGRET cr = CM_Get_Class_PropertyW(&cls, &key, &t, nullptr, &size, CM_CLASS_PROPERTY_INSTALLER);
    if (cr != CR_BUFFER_SMALL || !size) return {};
    std::vector<std::uint8_t> b(size);
    cr = CM_Get_Class_PropertyW(&cls, &key, &t, b.data(), &size, CM_CLASS_PROPERTY_INSTALLER);
    if (cr != CR_SUCCESS || t != DEVPROP_TYPE_STRING_LIST) return {};
    return split_multi(reinterpret_cast<const wchar_t*>(b.data()), size / sizeof(wchar_t));
}

std::wstring windows_dir()
{
    wchar_t buf[MAX_PATH]{};
    const UINT n = GetWindowsDirectoryW(buf, MAX_PATH);
    return n && n < MAX_PATH ? std::wstring(buf, n) : std::wstring(L"C:\\Windows");
}

// Device info set holding exactly one device, opened for SetupAPI calls.
struct DevInfo {
    HDEVINFO set = INVALID_HANDLE_VALUE;
    SP_DEVINFO_DATA data{sizeof(SP_DEVINFO_DATA)};
    DevInfo() = default;
    DevInfo(const DevInfo&) = delete;
    DevInfo& operator=(const DevInfo&) = delete;
    ~DevInfo()
    {
        if (set != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(set);
    }
};

std::expected<std::unique_ptr<DevInfo>, Error> open_info(std::wstring_view id)
{
    auto d = std::make_unique<DevInfo>();
    d->set = SetupDiCreateDeviceInfoList(nullptr, nullptr);
    if (d->set == INVALID_HANDLE_VALUE) return fail_last(L"cannot create a device list");
    const std::wstring s(id);
    if (!SetupDiOpenDeviceInfoW(d->set, s.c_str(), nullptr, 0, &d->data)) return fail_last(L"cannot open the device");
    return d;
}

bool needs_reboot(const DevInfo& d)
{
    SP_DEVINSTALL_PARAMS_W p{sizeof(p)};
    if (!SetupDiGetDeviceInstallParamsW(d.set, const_cast<SP_DEVINFO_DATA*>(&d.data), &p)) return false;
    return (p.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART)) != 0;
}

struct KeyName {
    const DEVPROPKEY* key;
    const wchar_t* name;
};

// Every documented key worth a readable name. Anything else still shows, by guid.
const KeyName kKeys[] = {
    {&DEVPKEY_NAME, L"Name"},
    {&DEVPKEY_Device_DeviceDesc, L"Device_DeviceDesc"},
    {&DEVPKEY_Device_HardwareIds, L"Device_HardwareIds"},
    {&DEVPKEY_Device_CompatibleIds, L"Device_CompatibleIds"},
    {&DEVPKEY_Device_Service, L"Device_Service"},
    {&DEVPKEY_Device_Class, L"Device_Class"},
    {&DEVPKEY_Device_ClassGuid, L"Device_ClassGuid"},
    {&DEVPKEY_Device_Driver, L"Device_Driver"},
    {&DEVPKEY_Device_ConfigFlags, L"Device_ConfigFlags"},
    {&DEVPKEY_Device_Manufacturer, L"Device_Manufacturer"},
    {&DEVPKEY_Device_FriendlyName, L"Device_FriendlyName"},
    {&DEVPKEY_Device_LocationInfo, L"Device_LocationInfo"},
    {&DEVPKEY_Device_PDOName, L"Device_PDOName"},
    {&DEVPKEY_Device_Capabilities, L"Device_Capabilities"},
    {&DEVPKEY_Device_UINumber, L"Device_UINumber"},
    {&DEVPKEY_Device_UpperFilters, L"Device_UpperFilters"},
    {&DEVPKEY_Device_LowerFilters, L"Device_LowerFilters"},
    {&DEVPKEY_Device_BusTypeGuid, L"Device_BusTypeGuid"},
    {&DEVPKEY_Device_LegacyBusType, L"Device_LegacyBusType"},
    {&DEVPKEY_Device_BusNumber, L"Device_BusNumber"},
    {&DEVPKEY_Device_EnumeratorName, L"Device_EnumeratorName"},
    {&DEVPKEY_Device_Security, L"Device_Security"},
    {&DEVPKEY_Device_SecuritySDS, L"Device_SecuritySDS"},
    {&DEVPKEY_Device_DevType, L"Device_DevType"},
    {&DEVPKEY_Device_Exclusive, L"Device_Exclusive"},
    {&DEVPKEY_Device_Characteristics, L"Device_Characteristics"},
    {&DEVPKEY_Device_Address, L"Device_Address"},
    {&DEVPKEY_Device_UINumberDescFormat, L"Device_UINumberDescFormat"},
    {&DEVPKEY_Device_PowerData, L"Device_PowerData"},
    {&DEVPKEY_Device_RemovalPolicy, L"Device_RemovalPolicy"},
    {&DEVPKEY_Device_RemovalPolicyDefault, L"Device_RemovalPolicyDefault"},
    {&DEVPKEY_Device_RemovalPolicyOverride, L"Device_RemovalPolicyOverride"},
    {&DEVPKEY_Device_InstallState, L"Device_InstallState"},
    {&DEVPKEY_Device_LocationPaths, L"Device_LocationPaths"},
    {&DEVPKEY_Device_BaseContainerId, L"Device_BaseContainerId"},
    {&DEVPKEY_Device_InstanceId, L"Device_InstanceId"},
    {&DEVPKEY_Device_DevNodeStatus, L"Device_DevNodeStatus"},
    {&DEVPKEY_Device_ProblemCode, L"Device_ProblemCode"},
    {&DEVPKEY_Device_EjectionRelations, L"Device_EjectionRelations"},
    {&DEVPKEY_Device_RemovalRelations, L"Device_RemovalRelations"},
    {&DEVPKEY_Device_PowerRelations, L"Device_PowerRelations"},
    {&DEVPKEY_Device_BusRelations, L"Device_BusRelations"},
    {&DEVPKEY_Device_Parent, L"Device_Parent"},
    {&DEVPKEY_Device_Children, L"Device_Children"},
    {&DEVPKEY_Device_Siblings, L"Device_Siblings"},
    {&DEVPKEY_Device_TransportRelations, L"Device_TransportRelations"},
    {&DEVPKEY_Device_ProblemStatus, L"Device_ProblemStatus"},
    {&DEVPKEY_Device_Reported, L"Device_Reported"},
    {&DEVPKEY_Device_Legacy, L"Device_Legacy"},
    {&DEVPKEY_Device_ContainerId, L"Device_ContainerId"},
    {&DEVPKEY_Device_InLocalMachineContainer, L"Device_InLocalMachineContainer"},
    {&DEVPKEY_Device_Model, L"Device_Model"},
    {&DEVPKEY_Device_ModelId, L"Device_ModelId"},
    {&DEVPKEY_Device_FriendlyNameAttributes, L"Device_FriendlyNameAttributes"},
    {&DEVPKEY_Device_ManufacturerAttributes, L"Device_ManufacturerAttributes"},
    {&DEVPKEY_Device_PresenceNotForDevice, L"Device_PresenceNotForDevice"},
    {&DEVPKEY_Device_SignalStrength, L"Device_SignalStrength"},
    {&DEVPKEY_Device_IsAssociateableByUserAction, L"Device_IsAssociateableByUserAction"},
    {&DEVPKEY_Device_ShowInUninstallUI, L"Device_ShowInUninstallUI"},
    {&DEVPKEY_Device_Numa_Proximity_Domain, L"Device_Numa_Proximity_Domain"},
    {&DEVPKEY_Device_DHP_Rebalance_Policy, L"Device_DHP_Rebalance_Policy"},
    {&DEVPKEY_Device_Numa_Node, L"Device_Numa_Node"},
    {&DEVPKEY_Device_BusReportedDeviceDesc, L"Device_BusReportedDeviceDesc"},
    {&DEVPKEY_Device_IsPresent, L"Device_IsPresent"},
    {&DEVPKEY_Device_HasProblem, L"Device_HasProblem"},
    {&DEVPKEY_Device_ConfigurationId, L"Device_ConfigurationId"},
    {&DEVPKEY_Device_ReportedDeviceIdsHash, L"Device_ReportedDeviceIdsHash"},
    {&DEVPKEY_Device_PhysicalDeviceLocation, L"Device_PhysicalDeviceLocation"},
    {&DEVPKEY_Device_BiosDeviceName, L"Device_BiosDeviceName"},
    {&DEVPKEY_Device_DriverProblemDesc, L"Device_DriverProblemDesc"},
    {&DEVPKEY_Device_DebuggerSafe, L"Device_DebuggerSafe"},
    {&DEVPKEY_Device_PostInstallInProgress, L"Device_PostInstallInProgress"},
    {&DEVPKEY_Device_Stack, L"Device_Stack"},
    {&DEVPKEY_Device_ExtendedConfigurationIds, L"Device_ExtendedConfigurationIds"},
    {&DEVPKEY_Device_IsRebootRequired, L"Device_IsRebootRequired"},
    {&DEVPKEY_Device_FirmwareDate, L"Device_FirmwareDate"},
    {&DEVPKEY_Device_FirmwareVersion, L"Device_FirmwareVersion"},
    {&DEVPKEY_Device_FirmwareRevision, L"Device_FirmwareRevision"},
    {&DEVPKEY_Device_DependencyProviders, L"Device_DependencyProviders"},
    {&DEVPKEY_Device_DependencyDependents, L"Device_DependencyDependents"},
    {&DEVPKEY_Device_SoftRestartSupported, L"Device_SoftRestartSupported"},
    {&DEVPKEY_Device_ExtendedAddress, L"Device_ExtendedAddress"},
    {&DEVPKEY_Device_SessionId, L"Device_SessionId"},
    {&DEVPKEY_Device_InstallDate, L"Device_InstallDate"},
    {&DEVPKEY_Device_FirstInstallDate, L"Device_FirstInstallDate"},
    {&DEVPKEY_Device_LastArrivalDate, L"Device_LastArrivalDate"},
    {&DEVPKEY_Device_LastRemovalDate, L"Device_LastRemovalDate"},
    {&DEVPKEY_Device_DriverDate, L"Device_DriverDate"},
    {&DEVPKEY_Device_DriverVersion, L"Device_DriverVersion"},
    {&DEVPKEY_Device_DriverDesc, L"Device_DriverDesc"},
    {&DEVPKEY_Device_DriverInfPath, L"Device_DriverInfPath"},
    {&DEVPKEY_Device_DriverInfSection, L"Device_DriverInfSection"},
    {&DEVPKEY_Device_DriverInfSectionExt, L"Device_DriverInfSectionExt"},
    {&DEVPKEY_Device_MatchingDeviceId, L"Device_MatchingDeviceId"},
    {&DEVPKEY_Device_DriverProvider, L"Device_DriverProvider"},
    {&DEVPKEY_Device_DriverPropPageProvider, L"Device_DriverPropPageProvider"},
    {&DEVPKEY_Device_DriverCoInstallers, L"Device_DriverCoInstallers"},
    {&DEVPKEY_Device_ResourcePickerTags, L"Device_ResourcePickerTags"},
    {&DEVPKEY_Device_ResourcePickerExceptions, L"Device_ResourcePickerExceptions"},
    {&DEVPKEY_Device_DriverRank, L"Device_DriverRank"},
    {&DEVPKEY_Device_DriverLogoLevel, L"Device_DriverLogoLevel"},
    {&DEVPKEY_Device_NoConnectSound, L"Device_NoConnectSound"},
    {&DEVPKEY_Device_GenericDriverInstalled, L"Device_GenericDriverInstalled"},
    {&DEVPKEY_Device_AdditionalSoftwareRequested, L"Device_AdditionalSoftwareRequested"},
    {&DEVPKEY_Device_SafeRemovalRequired, L"Device_SafeRemovalRequired"},
    {&DEVPKEY_Device_SafeRemovalRequiredOverride, L"Device_SafeRemovalRequiredOverride"},
    {&DEVPKEY_DrvPkg_Model, L"DrvPkg_Model"},
    {&DEVPKEY_DrvPkg_VendorWebSite, L"DrvPkg_VendorWebSite"},
    {&DEVPKEY_DrvPkg_DetailedDescription, L"DrvPkg_DetailedDescription"},
    {&DEVPKEY_DrvPkg_DocumentationLink, L"DrvPkg_DocumentationLink"},
    {&DEVPKEY_DrvPkg_Icon, L"DrvPkg_Icon"},
    {&DEVPKEY_DrvPkg_BrandingIcon, L"DrvPkg_BrandingIcon"},
    {&DEVPKEY_PciDevice_DeviceType, L"PciDevice_DeviceType"},
    {&DEVPKEY_PciDevice_CurrentSpeedAndMode, L"PciDevice_CurrentSpeedAndMode"},
    {&DEVPKEY_PciDevice_BaseClass, L"PciDevice_BaseClass"},
    {&DEVPKEY_PciDevice_SubClass, L"PciDevice_SubClass"},
    {&DEVPKEY_PciDevice_ProgIf, L"PciDevice_ProgIf"},
    {&DEVPKEY_PciDevice_CurrentPayloadSize, L"PciDevice_CurrentPayloadSize"},
    {&DEVPKEY_PciDevice_MaxPayloadSize, L"PciDevice_MaxPayloadSize"},
    {&DEVPKEY_PciDevice_MaxReadRequestSize, L"PciDevice_MaxReadRequestSize"},
    {&DEVPKEY_PciDevice_CurrentLinkSpeed, L"PciDevice_CurrentLinkSpeed"},
    {&DEVPKEY_PciDevice_CurrentLinkWidth, L"PciDevice_CurrentLinkWidth"},
    {&DEVPKEY_PciDevice_MaxLinkSpeed, L"PciDevice_MaxLinkSpeed"},
    {&DEVPKEY_PciDevice_MaxLinkWidth, L"PciDevice_MaxLinkWidth"},
    {&DEVPKEY_PciDevice_ExpressSpecVersion, L"PciDevice_ExpressSpecVersion"},
    {&DEVPKEY_PciDevice_InterruptSupport, L"PciDevice_InterruptSupport"},
    {&DEVPKEY_PciDevice_InterruptMessageMaximum, L"PciDevice_InterruptMessageMaximum"},
    {&DEVPKEY_PciDevice_BarTypes, L"PciDevice_BarTypes"},
    {&DEVPKEY_PciDevice_AERCapabilityPresent, L"PciDevice_AERCapabilityPresent"},
    {&DEVPKEY_PciDevice_FirmwareErrorHandling, L"PciDevice_FirmwareErrorHandling"},
    {&DEVPKEY_PciDevice_Uncorrectable_Error_Mask, L"PciDevice_Uncorrectable_Error_Mask"},
    {&DEVPKEY_PciDevice_Uncorrectable_Error_Severity, L"PciDevice_Uncorrectable_Error_Severity"},
    {&DEVPKEY_PciDevice_Correctable_Error_Mask, L"PciDevice_Correctable_Error_Mask"},
    {&DEVPKEY_PciDevice_ECRC_Errors, L"PciDevice_ECRC_Errors"},
    {&DEVPKEY_PciDevice_Error_Reporting, L"PciDevice_Error_Reporting"},
    {&DEVPKEY_PciDevice_RootError_Reporting, L"PciDevice_RootError_Reporting"},
    {&DEVPKEY_PciDevice_S0WakeupSupported, L"PciDevice_S0WakeupSupported"},
    {&DEVPKEY_PciDevice_SriovSupport, L"PciDevice_SriovSupport"},
    {&DEVPKEY_PciDevice_AcsSupport, L"PciDevice_AcsSupport"},
    {&DEVPKEY_PciDevice_AriSupport, L"PciDevice_AriSupport"},
    {&DEVPKEY_PciDevice_AtsSupport, L"PciDevice_AtsSupport"},
};

std::wstring key_name(const DEVPROPKEY& k)
{
    for (const auto& e : kKeys)
        if (IsEqualGUID(e.key->fmtid, k.fmtid) && e.key->pid == k.pid) return e.name;
    return std::format(L"{} {}", guid_text(k.fmtid), k.pid);
}

std::wstring key_category(std::wstring_view name)
{
    if (name.starts_with(L"{")) return L"other";
    const auto u = name.find(L'_');
    std::wstring head = lower(u == std::wstring_view::npos ? name : name.substr(0, u));
    if (head == L"device") {
        const auto rest = name.substr(u + 1);
        if (rest.starts_with(L"Driver") || rest == L"MatchingDeviceId" || rest == L"GenericDriverInstalled")
            return L"driver";
        if (rest.find(L"Date") != std::wstring_view::npos) return L"dates";
        if (rest.ends_with(L"Relations") || rest == L"Parent" || rest == L"Children" || rest == L"Siblings"
            || rest.starts_with(L"Dependency"))
            return L"relations";
    }
    return head;
}

} // namespace

std::expected<std::vector<Device>, Error> enumerate(bool include_phantoms)
{
    ULONG len = 0;
    CONFIGRET cr = CR_SUCCESS;
    std::vector<wchar_t> ids;
    // The list can grow between the size and the fetch; retry a few times.
    for (int attempt = 0; attempt < 4; ++attempt) {
        cr = CM_Get_Device_ID_List_SizeW(&len, nullptr, CM_GETIDLIST_FILTER_NONE);
        if (cr != CR_SUCCESS) return fail_cr(L"cannot size the device list", cr);
        ids.assign(len + 64, L'\0');
        cr = CM_Get_Device_ID_ListW(nullptr, ids.data(), ULONG(ids.size()), CM_GETIDLIST_FILTER_NONE);
        if (cr != CR_BUFFER_SMALL) break;
    }
    if (cr != CR_SUCCESS) return fail_cr(L"cannot list devices", cr);

    std::vector<Device> out;
    for (const auto& id : split_multi(ids.data(), ids.size())) {
        DEVINST dn = 0;
        if (CM_Locate_DevNodeW(&dn, const_cast<wchar_t*>(id.c_str()), CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS) continue;
        ULONG status = 0, problem = 0;
        const bool present = CM_Get_DevNode_Status(&status, &problem, dn, 0) == CR_SUCCESS;
        if (!present && !include_phantoms) continue;

        Device d;
        d.id = id;
        d.present = present;
        d.status = present ? status : 0;
        d.problem = present ? problem : 0;
        d.hidden = present && (status & DN_NO_SHOW_IN_DM);
        d.parent = prop_string(dn, DEVPKEY_Device_Parent);
        if (d.parent.empty() && present) {
            DEVINST p = 0;
            if (CM_Get_Parent(&p, dn, 0) == CR_SUCCESS) {
                wchar_t buf[MAX_DEVICE_ID_LEN + 1]{};
                if (CM_Get_Device_IDW(p, buf, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS) d.parent = buf;
            }
        }
        d.description = prop_string(dn, DEVPKEY_Device_DeviceDesc);
        const auto friendly = prop_string(dn, DEVPKEY_Device_FriendlyName);
        d.name = !friendly.empty() ? friendly : !d.description.empty() ? d.description : id;
        d.class_name = prop_string(dn, DEVPKEY_Device_Class);
        d.class_guid = guid_prop(dn, DEVPKEY_Device_ClassGuid);
        d.manufacturer = prop_string(dn, DEVPKEY_Device_Manufacturer);
        d.location = prop_string(dn, DEVPKEY_Device_LocationInfo);
        d.enumerator = prop_string(dn, DEVPKEY_Device_EnumeratorName);
        d.service = prop_string(dn, DEVPKEY_Device_Service);
        d.driver_version = prop_string(dn, DEVPKEY_Device_DriverVersion);
        d.driver_date = filetime_text(prop_pod<std::uint64_t>(dn, DEVPKEY_Device_DriverDate));
        d.driver_provider = prop_string(dn, DEVPKEY_Device_DriverProvider);
        d.inf = prop_string(dn, DEVPKEY_Device_DriverInfPath);
        d.hardware_ids = prop_list(dn, DEVPKEY_Device_HardwareIds);
        d.problem_status = prop_pod<std::uint32_t>(dn, DEVPKEY_Device_ProblemStatus);
        d.last_arrival = prop_pod<std::uint64_t>(dn, DEVPKEY_Device_LastArrivalDate);
        d.last_removal = prop_pod<std::uint64_t>(dn, DEVPKEY_Device_LastRemovalDate);
        out.push_back(std::move(d));
    }
    return out;
}

std::expected<std::vector<Property>, Error> properties(std::wstring_view id)
{
    auto dn = locate(id);
    if (!dn) return std::unexpected(dn.error());
    ULONG count = 0;
    CONFIGRET cr = CM_Get_DevNode_Property_Keys(*dn, nullptr, &count, 0);
    if (cr != CR_BUFFER_SMALL && cr != CR_SUCCESS) return fail_cr(L"cannot list properties", cr);
    std::vector<DEVPROPKEY> keys(count);
    if (count) {
        cr = CM_Get_DevNode_Property_Keys(*dn, keys.data(), &count, 0);
        if (cr != CR_SUCCESS) return fail_cr(L"cannot list properties", cr);
        keys.resize(count);
    }
    std::vector<Property> out;
    std::vector<std::uint8_t> buf;
    for (const auto& k : keys) {
        DEVPROPTYPE t = 0;
        if (!get_prop(*dn, k, t, buf)) continue;
        Property p;
        p.name = key_name(k);
        p.category = key_category(p.name);
        p.type = t;
        p.value = format_property(t, buf.data(), buf.size());
        if (IsEqualDevPropKey(k, DEVPKEY_Device_ProblemCode)) {
            std::uint32_t code = 0;
            if (read_pod(buf.data(), buf.size(), code) && code) p.value += L"  " + problem_text(code);
        } else if (IsEqualDevPropKey(k, DEVPKEY_Device_DevNodeStatus)) {
            std::uint32_t s = 0;
            if (read_pod(buf.data(), buf.size(), s)) {
                std::wstring words;
                for (const auto& w : status_words(s)) words += (words.empty() ? L"" : L", ") + w;
                if (!words.empty()) p.value += L"  " + words;
            }
        }
        out.push_back(std::move(p));
    }
    std::sort(out.begin(), out.end(), [](const Property& a, const Property& b) {
        return a.category != b.category ? a.category < b.category : a.name < b.name;
    });
    return out;
}

std::expected<std::vector<Resource>, Error> resources(std::wstring_view id)
{
    auto dn = locate(id);
    if (!dn) return std::unexpected(dn.error());
    std::vector<Resource> out;
    for (ULONG which : {ULONG(ALLOC_LOG_CONF), ULONG(BOOT_LOG_CONF)}) {
        LOG_CONF lc = 0;
        if (CM_Get_First_Log_Conf(&lc, *dn, which) != CR_SUCCESS) continue;
        RES_DES rd = 0;
        RESOURCEID type = 0;
        CONFIGRET cr = CM_Get_Next_Res_Des(&rd, lc, ResType_All, &type, 0);
        while (cr == CR_SUCCESS) {
            ULONG size = 0;
            if (CM_Get_Res_Des_Data_Size(&size, rd, 0) == CR_SUCCESS && size) {
                std::vector<std::uint8_t> data(size);
                ResourceText rt;
                if (CM_Get_Res_Des_Data(rd, data.data(), size, 0) == CR_SUCCESS
                    && decode_resource(type, data.data(), data.size(), rt))
                    out.push_back({rt.kind, rt.text, which == BOOT_LOG_CONF});
            }
            RES_DES next = 0;
            cr = CM_Get_Next_Res_Des(&next, rd, ResType_All, &type, 0);
            CM_Free_Res_Des_Handle(rd);
            rd = next;
        }
        CM_Free_Log_Conf_Handle(lc);
        // A boot configuration only matters when nothing was allocated.
        if (!out.empty()) break;
    }
    return out;
}

std::expected<Stack, Error> driver_stack(std::wstring_view id)
{
    auto dn = locate(id);
    if (!dn) return std::unexpected(dn.error());
    Stack s;
    s.live = prop_list(*dn, DEVPKEY_Device_Stack);

    GUID cls{};
    bool has_class = false;
    {
        DEVPROPTYPE t;
        std::vector<std::uint8_t> b;
        has_class = get_prop(*dn, DEVPKEY_Device_ClassGuid, t, b) && read_pod(b.data(), b.size(), cls);
    }
    auto add = [&](const std::vector<std::wstring>& names, const wchar_t* role) {
        for (const auto& n : names) s.drivers.push_back({n, role, {}, 0xffffffff});
    };
    add(prop_list(*dn, DEVPKEY_Device_UpperFilters), L"upper filter");
    if (has_class) add(class_filters(cls, DEVPKEY_DeviceClass_UpperFilters), L"class upper filter");
    const auto svc = prop_string(*dn, DEVPKEY_Device_Service);
    if (!svc.empty()) s.drivers.push_back({svc, L"function", {}, 0xffffffff});
    add(prop_list(*dn, DEVPKEY_Device_LowerFilters), L"lower filter");
    if (has_class) add(class_filters(cls, DEVPKEY_DeviceClass_LowerFilters), L"class lower filter");

    const auto win = windows_dir();
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    for (auto& e : s.drivers) {
        std::wstring image;
        if (scm) {
            if (SC_HANDLE h = OpenServiceW(scm, e.service.c_str(), SERVICE_QUERY_CONFIG)) {
                DWORD need = 0;
                QueryServiceConfigW(h, nullptr, 0, &need);
                if (need) {
                    std::vector<std::uint8_t> b(need);
                    auto* c = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(b.data());
                    if (QueryServiceConfigW(h, c, need, &need)) {
                        image = c->lpBinaryPathName ? c->lpBinaryPathName : L"";
                        e.start = c->dwStartType;
                    }
                }
                CloseServiceHandle(h);
            }
        }
        e.image = driver_image_path(image, e.service, win);
    }
    if (scm) CloseServiceHandle(scm);
    return s;
}

namespace {

UINT CALLBACK collect_files(PVOID ctx, UINT notification, UINT_PTR param1, UINT_PTR)
{
    if (notification == SPFILENOTIFY_QUEUESCAN && param1) {
        auto* v = static_cast<std::vector<std::wstring>*>(ctx);
        v->emplace_back(reinterpret_cast<const wchar_t*>(param1));
    }
    return NO_ERROR;
}

} // namespace

std::expected<DriverInfo, Error> installed_driver(std::wstring_view id)
{
    auto d = open_info(id);
    if (!d) return std::unexpected(d.error());
    DevInfo& di = **d;

    SP_DEVINSTALL_PARAMS_W p{sizeof(p)};
    if (!SetupDiGetDeviceInstallParamsW(di.set, &di.data, &p)) return fail_last(L"cannot read install parameters");
    p.FlagsEx |= DI_FLAGSEX_INSTALLEDDRIVER | DI_FLAGSEX_ALLOWEXCLUDEDDRVS;
    if (!SetupDiSetDeviceInstallParamsW(di.set, &di.data, &p)) return fail_last(L"cannot set install parameters");
    if (!SetupDiBuildDriverInfoList(di.set, &di.data, SPDIT_CLASSDRIVER)) return fail_last(L"cannot read the installed driver");

    DriverInfo out;
    SP_DRVINFO_DATA_W dv{sizeof(dv)};
    if (!SetupDiEnumDriverInfoW(di.set, &di.data, SPDIT_CLASSDRIVER, 0, &dv)) {
        const DWORD e = GetLastError();
        SetupDiDestroyDriverInfoList(di.set, &di.data, SPDIT_CLASSDRIVER);
        return fail(L"no driver is installed", e);
    }
    out.description = dv.Description;
    out.provider = dv.ProviderName;
    out.manufacturer = dv.MfgName;
    out.version = std::format(L"{}.{}.{}.{}", (dv.DriverVersion >> 48) & 0xffff, (dv.DriverVersion >> 32) & 0xffff,
                              (dv.DriverVersion >> 16) & 0xffff, dv.DriverVersion & 0xffff);
    out.date = filetime_text((std::uint64_t(dv.DriverDate.dwHighDateTime) << 32) | dv.DriverDate.dwLowDateTime);
    {
        DWORD need = 0;
        SetupDiGetDriverInfoDetailW(di.set, &di.data, &dv, nullptr, 0, &need);
        if (need >= sizeof(SP_DRVINFO_DETAIL_DATA_W)) {
            std::vector<std::uint8_t> b(need);
            auto* det = reinterpret_cast<SP_DRVINFO_DETAIL_DATA_W*>(b.data());
            det->cbSize = sizeof(SP_DRVINFO_DETAIL_DATA_W);
            if (SetupDiGetDriverInfoDetailW(di.set, &di.data, &dv, det, need, nullptr)) {
                out.inf_path = det->InfFileName;
                out.section = det->SectionName;
            }
        }
    }

    // Device Manager's driver-details list comes from the same trick: select the
    // installed driver and let the class installer queue its files into a queue we
    // own, with DI_NOVCP so nothing is committed.
    if (SetupDiSetSelectedDriverW(di.set, &di.data, &dv)) {
        HSPFILEQ q = SetupOpenFileQueue();
        if (q != INVALID_HANDLE_VALUE) {
            SP_DEVINSTALL_PARAMS_W ip{sizeof(ip)};
            if (SetupDiGetDeviceInstallParamsW(di.set, &di.data, &ip)) {
                ip.FileQueue = q;
                ip.Flags |= DI_NOVCP;
                if (SetupDiSetDeviceInstallParamsW(di.set, &di.data, &ip)
                    && SetupDiCallClassInstaller(DIF_INSTALLDEVICEFILES, di.set, &di.data)) {
                    DWORD result = 0;
                    SetupScanFileQueueW(q, SPQ_SCAN_USE_CALLBACK, nullptr, collect_files, &out.files, &result);
                }
                ip.FileQueue = nullptr;
                ip.Flags &= ~DWORD(DI_NOVCP);
                SetupDiSetDeviceInstallParamsW(di.set, &di.data, &ip);
            }
            SetupCloseFileQueue(q);
        }
    }
    SetupDiDestroyDriverInfoList(di.set, &di.data, SPDIT_CLASSDRIVER);

    std::sort(out.files.begin(), out.files.end(), [](const auto& a, const auto& b) { return lower(a) < lower(b); });
    out.files.erase(std::unique(out.files.begin(), out.files.end(),
                                [](const auto& a, const auto& b) { return lower(a) == lower(b); }),
                    out.files.end());
    return out;
}

namespace {

std::wstring inf_string(HINF h, const wchar_t* section, const wchar_t* key, DWORD field = 1)
{
    INFCONTEXT ctx{};
    if (!SetupFindFirstLineW(h, section, key, &ctx)) return {};
    wchar_t buf[512]{};
    DWORD need = 0;
    if (!SetupGetStringFieldW(&ctx, field, buf, DWORD(std::size(buf)), &need)) return {};
    return buf;
}

} // namespace

std::expected<std::vector<Package>, Error> driver_store()
{
    const std::filesystem::path infdir = std::filesystem::path(windows_dir()) / L"INF";
    std::vector<Package> out;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(infdir, ec)) {
        const auto name = e.path().filename().wstring();
        if (!is_oem_inf(name)) continue;
        Package p;
        p.inf = lower(name);
        const auto full = e.path().wstring();
        HINF h = SetupOpenInfFileW(full.c_str(), nullptr, INF_STYLE_WIN4, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            p.provider = inf_string(h, L"Version", L"Provider");
            p.class_name = inf_string(h, L"Version", L"Class");
            p.date = inf_string(h, L"Version", L"DriverVer", 1);
            p.version = inf_string(h, L"Version", L"DriverVer", 2);
            std::wstring cat = inf_string(h, L"Version", L"CatalogFile.NTamd64");
            if (cat.empty()) cat = inf_string(h, L"Version", L"CatalogFile");
            SetupCloseInfFile(h);
            p.catalog = cat;
        }
        // The original file name is recorded in the PNF beside the published INF.
        DWORD need = 0;
        if (SetupGetInfInformationW(full.c_str(), INFINFO_INF_NAME_IS_ABSOLUTE, nullptr, 0, &need) && need) {
            std::vector<std::uint8_t> b(need);
            auto* info = reinterpret_cast<SP_INF_INFORMATION*>(b.data());
            if (SetupGetInfInformationW(full.c_str(), INFINFO_INF_NAME_IS_ABSOLUTE, info, need, nullptr)) {
                SP_ORIGINAL_FILE_INFO_W ofi{sizeof(ofi)};
                if (SetupQueryInfOriginalFileInformationW(info, 0, nullptr, &ofi)) {
                    p.original = ofi.OriginalInfName;
                    if (p.catalog.empty()) p.catalog = ofi.OriginalCatalogName;
                }
            }
        }
        wchar_t store[MAX_PATH]{};
        DWORD sneed = 0;
        if (SetupGetInfDriverStoreLocationW(full.c_str(), nullptr, nullptr, store, MAX_PATH, &sneed)) {
            p.store_path = std::filesystem::path(store).parent_path().wstring();
            if (!p.catalog.empty()) p.catalog = (std::filesystem::path(p.store_path) / p.catalog).wstring();
        } else {
            p.catalog.clear();
        }
        out.push_back(std::move(p));
    }
    if (ec) return fail(L"cannot read the INF folder", DWORD(ec.value()));
    std::sort(out.begin(), out.end(), [](const Package& a, const Package& b) {
        const auto na = std::wcstoul(a.inf.c_str() + 3, nullptr, 10);
        const auto nb = std::wcstoul(b.inf.c_str() + 3, nullptr, 10);
        return na < nb;
    });
    return out;
}

Change set_enabled(std::wstring_view id, bool enabled)
{
    if (auto a = need_admin(); !a) return std::unexpected(a.error());
    auto d = open_info(id);
    if (!d) return std::unexpected(d.error());
    SP_PROPCHANGE_PARAMS pc{};
    pc.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
    pc.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
    pc.StateChange = enabled ? DICS_ENABLE : DICS_DISABLE;
    pc.Scope = DICS_FLAG_GLOBAL;
    if (!SetupDiSetClassInstallParamsW((*d)->set, &(*d)->data, &pc.ClassInstallHeader, sizeof(pc)))
        return fail_last(L"cannot prepare the change");
    if (!SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, (*d)->set, &(*d)->data))
        return fail_last(enabled ? L"cannot enable the device" : L"cannot disable the device");
    return needs_reboot(**d);
}

Change uninstall(std::wstring_view id, bool delete_package)
{
    if (auto a = need_admin(); !a) return std::unexpected(a.error());
    std::wstring inf;
    if (auto dn = locate(id)) inf = prop_string(*dn, DEVPKEY_Device_DriverInfPath);
    auto d = open_info(id);
    if (!d) return std::unexpected(d.error());
    BOOL reboot = FALSE;
    if (!DiUninstallDevice(nullptr, (*d)->set, &(*d)->data, 0, &reboot)) {
        // Phantoms sometimes refuse DiUninstallDevice but accept the plain removal.
        const DWORD e = GetLastError();
        if (!SetupDiCallClassInstaller(DIF_REMOVE, (*d)->set, &(*d)->data)) return fail(L"cannot uninstall the device", e);
        reboot = needs_reboot(**d);
    }
    if (delete_package && is_oem_inf(inf)) {
        if (!SetupUninstallOEMInfW(inf.c_str(), 0, nullptr))
            return fail(std::format(L"device removed, but {} stays in the store", inf), GetLastError());
    }
    return reboot != FALSE;
}

Change scan_for_changes()
{
    DEVINST root = 0;
    CONFIGRET cr = CM_Locate_DevNodeW(&root, nullptr, CM_LOCATE_DEVNODE_NORMAL);
    if (cr != CR_SUCCESS) return fail_cr(L"cannot find the device tree root", cr);
    cr = CM_Reenumerate_DevNode(root, CM_REENUMERATE_SYNCHRONOUS | CM_REENUMERATE_RETRY_INSTALLATION);
    if (cr != CR_SUCCESS) return fail_cr(L"scan failed", cr);
    return false;
}

Change update_driver(std::wstring_view id, std::wstring_view path)
{
    if (auto a = need_admin(); !a) return std::unexpected(a.error());
    std::vector<std::wstring> infs;
    std::error_code ec;
    const std::filesystem::path root(path);
    if (std::filesystem::is_directory(root, ec)) {
        for (auto it = std::filesystem::recursive_directory_iterator(
                 root, std::filesystem::directory_options::skip_permission_denied, ec);
             it != std::filesystem::recursive_directory_iterator() && infs.size() < 4000; it.increment(ec)) {
            if (ec) break;
            if (it->is_regular_file(ec) && lower(it->path().extension().wstring()) == L".inf")
                infs.push_back(it->path().wstring());
        }
    } else if (lower(root.extension().wstring()) == L".inf" && std::filesystem::exists(root, ec)) {
        infs.push_back(root.wstring());
    }
    if (infs.empty()) return std::unexpected(Error(L"no .inf files at that location"));

    auto d = open_info(id);
    if (!d) return std::unexpected(d.error());
    DevInfo& di = **d;
    // One INF at a time, appended into a single list, so a folder of unrelated
    // packages is searched as thoroughly as a single file.
    for (const auto& inf : infs) {
        SP_DEVINSTALL_PARAMS_W p{sizeof(p)};
        if (!SetupDiGetDeviceInstallParamsW(di.set, &di.data, &p)) return fail_last(L"cannot read install parameters");
        p.Flags |= DI_ENUMSINGLEINF;
        p.FlagsEx |= DI_FLAGSEX_APPENDDRIVERLIST | DI_FLAGSEX_ALLOWEXCLUDEDDRVS;
        if (inf.size() >= MAX_PATH) continue;
        wcsncpy_s(p.DriverPath, inf.c_str(), _TRUNCATE);
        if (!SetupDiSetDeviceInstallParamsW(di.set, &di.data, &p)) continue;
        SetupDiBuildDriverInfoList(di.set, &di.data, SPDIT_COMPATDRIVER);
    }
    if (!SetupDiCallClassInstaller(DIF_SELECTBESTCOMPATDRV, di.set, &di.data)) {
        const DWORD e = GetLastError();
        SetupDiDestroyDriverInfoList(di.set, &di.data, SPDIT_COMPATDRIVER);
        return fail(L"no driver there matches this device", e);
    }
    SP_DRVINFO_DATA_W dv{sizeof(dv)};
    if (!SetupDiGetSelectedDriverW(di.set, &di.data, &dv)) {
        const DWORD e = GetLastError();
        SetupDiDestroyDriverInfoList(di.set, &di.data, SPDIT_COMPATDRIVER);
        return fail(L"no driver was selected", e);
    }
    BOOL reboot = FALSE;
    const BOOL ok = DiInstallDevice(nullptr, di.set, &di.data, &dv, DIIDFLAG_NOFINISHINSTALLUI, &reboot);
    const DWORD e = GetLastError();
    SetupDiDestroyDriverInfoList(di.set, &di.data, SPDIT_COMPATDRIVER);
    if (!ok) return fail(L"cannot install the driver", e);
    return reboot != FALSE;
}

Change rollback(std::wstring_view id)
{
    if (auto a = need_admin(); !a) return std::unexpected(a.error());
    auto d = open_info(id);
    if (!d) return std::unexpected(d.error());
    BOOL reboot = FALSE;
    if (!DiRollbackDriver((*d)->set, &(*d)->data, nullptr, ROLLBACK_FLAG_NO_UI, &reboot))
        return fail_last(L"cannot roll back the driver");
    return reboot != FALSE;
}

Change remove_package(std::wstring_view inf, bool force)
{
    if (!is_oem_inf(inf)) return std::unexpected(Error(L"only third-party packages (oemN.inf) can be removed"));
    if (auto a = need_admin(); !a) return std::unexpected(a.error());
    const std::wstring name = lower(inf);
    if (!SetupUninstallOEMInfW(name.c_str(), force ? SUOI_FORCEDELETE : 0, nullptr)) {
        const DWORD e = GetLastError();
        if (!force && e == ERROR_INF_IN_USE_BY_DEVICES)
            return std::unexpected(Error(L"a device still uses this package; uninstall the device first or force it"));
        return fail(L"cannot remove the package", e);
    }
    return false;
}

struct Watcher::Shared {
    std::mutex lock;
    Callback cb;
};

namespace {

DWORD CALLBACK on_notify(HCMNOTIFICATION, PVOID ctx, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA data, DWORD)
{
    auto* shared = static_cast<Watcher::Shared*>(ctx);
    if (!shared || !data || data->FilterType != CM_NOTIFY_FILTER_TYPE_DEVICEINSTANCE) return ERROR_SUCCESS;
    Watcher::Kind k;
    switch (action) {
    case CM_NOTIFY_ACTION_DEVICEINSTANCEENUMERATED: k = Watcher::Kind::Arrived; break;
    case CM_NOTIFY_ACTION_DEVICEINSTANCESTARTED: k = Watcher::Kind::Started; break;
    case CM_NOTIFY_ACTION_DEVICEINSTANCEREMOVED: k = Watcher::Kind::Removed; break;
    default: return ERROR_SUCCESS;
    }
    std::lock_guard g(shared->lock);
    if (shared->cb) shared->cb(k, data->u.DeviceInstance.InstanceId);
    return ERROR_SUCCESS;
}

} // namespace

Watcher::Watcher(Callback cb) : shared_(std::make_shared<Shared>())
{
    shared_->cb = std::move(cb);
    CM_NOTIFY_FILTER f{};
    f.cbSize = sizeof(f);
    f.Flags = CM_NOTIFY_FILTER_FLAG_ALL_DEVICE_INSTANCES;
    f.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINSTANCE;
    HCMNOTIFICATION h = nullptr;
    if (CM_Register_Notification(&f, shared_.get(), on_notify, &h) == CR_SUCCESS) handle_ = h;
}

Watcher::~Watcher()
{
    // CM_Unregister_Notification waits for callbacks in flight, so the shared state
    // outlives every call; clearing the callback first stops new work promptly.
    {
        std::lock_guard g(shared_->lock);
        shared_->cb = nullptr;
    }
    if (handle_) CM_Unregister_Notification(static_cast<HCMNOTIFICATION>(handle_));
}

} // namespace ring0::dev
