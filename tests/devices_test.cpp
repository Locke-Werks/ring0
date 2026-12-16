// SPDX-License-Identifier: GPL-3.0-or-later
// Pure-function checks for core/devices_parse plus a read-only live pass over the
// configuration manager. Nothing here changes a device or the driver store.
#include "core/devices.hpp"
#include "core/devices_parse.hpp"

#include <cstdio>
#include <cstring>

using namespace ring0::dev;

static int failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL %s\n", what); ++failures; }
}

template <class T>
static std::vector<std::uint8_t> bytes_of(const T& v)
{
    std::vector<std::uint8_t> b(sizeof(T));
    std::memcpy(b.data(), &v, sizeof(T));
    return b;
}

static void pure()
{
    check(problem_text(0).empty(), "no problem, no text");
    check(problem_text(22) == L"disabled", "code 22");
    check(problem_text(28) == L"no driver is installed for it", "code 28");
    check(problem_text(43).find(L"reported a failure") != std::wstring::npos, "code 43");
    check(problem_text(999) == L"problem code 999", "unknown code");

    const auto w = status_words(DN_STARTED | DN_DRIVER_LOADED | DN_NO_SHOW_IN_DM);
    check(w.size() == 3 && w[0] == L"started" && w[2] == L"hidden", "status words");

    check(is_oem_inf(L"oem12.inf") && is_oem_inf(L"OEM0.INF"), "oem names");
    check(!is_oem_inf(L"oem.inf") && !is_oem_inf(L"oemx.inf") && !is_oem_inf(L"usb.inf"), "non-oem names");
    check(!is_oem_inf(L"..\\oem1.inf") && !is_oem_inf(L"c:\\windows\\inf\\oem1.inf"), "paths refused");

    const std::wstring win = L"C:\\Windows";
    check(driver_image_path(L"\\SystemRoot\\System32\\drivers\\usbhub3.sys", L"usbhub3", win)
              == L"C:\\Windows\\System32\\drivers\\usbhub3.sys", "systemroot form");
    check(driver_image_path(L"System32\\drivers\\x.sys", L"x", win) == L"C:\\Windows\\System32\\drivers\\x.sys",
          "relative form");
    check(driver_image_path(L"\\??\\D:\\tools\\k.sys", L"k", win) == L"D:\\tools\\k.sys", "dos device form");
    check(driver_image_path(L"", L"disk", L"C:\\Windows\\") == L"C:\\Windows\\System32\\drivers\\disk.sys",
          "empty means default");
    check(driver_image_path(L"\"C:\\a b\\c.sys\"", L"c", win) == L"C:\\a b\\c.sys", "quoted");

    {
        std::uint32_t v = 42;
        auto b = bytes_of(v);
        check(format_property(DEVPROP_TYPE_UINT32, b.data(), b.size()) == L"42 (0x0000002a)", "uint32");
        std::uint8_t t = 1;
        auto bb = bytes_of(t);
        check(format_property(DEVPROP_TYPE_BOOLEAN, bb.data(), bb.size()) == L"true", "bool");
        const wchar_t list[] = L"a\0bc\0\0";
        check(format_property(DEVPROP_TYPE_STRING_LIST, reinterpret_cast<const std::uint8_t*>(list), sizeof(list))
                  == L"a\nbc", "string list");
        const wchar_t s[] = L"hello";
        check(format_property(DEVPROP_TYPE_STRING, reinterpret_cast<const std::uint8_t*>(s), sizeof(s)) == L"hello",
              "string");
        GUID g{0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
        auto gb = bytes_of(g);
        check(format_property(DEVPROP_TYPE_GUID, gb.data(), gb.size()) == L"{4D36E968-E325-11CE-BFC1-08002BE10318}",
              "guid");
        std::uint64_t ft = 132539328000000000ULL;   // 2021-01-01 00:00 utc
        auto fb = bytes_of(ft);
        check(format_property(DEVPROP_TYPE_FILETIME, fb.data(), fb.size()) == L"2021-01-01", "filetime date");
        std::uint16_t arr[] = {1, 2, 3};
        check(format_property(DEVPROP_TYPE_UINT16 | DEVPROP_TYPEMOD_ARRAY, reinterpret_cast<const std::uint8_t*>(arr),
                              sizeof(arr)) == L"1, 2, 3", "uint16 array");
        std::uint8_t raw[] = {0xde, 0xad};
        check(format_property(DEVPROP_TYPE_BINARY, raw, sizeof(raw)) == L"de ad", "binary");
        check(format_property(DEVPROP_TYPE_UINT32, raw, sizeof(raw)).empty(), "short buffer is empty, not garbage");
    }

    {
        ResourceText rt;
        IRQ_DES irq{};
        irq.IRQD_Alloc_Num = 16;
        auto b = bytes_of(irq);
        check(decode_resource(ResType_IRQ, b.data(), b.size(), rt) && rt.kind == L"irq" && rt.text == L"16", "irq");
        irq.IRQD_Alloc_Num = 0xFFFFFFFAu;
        b = bytes_of(irq);
        check(decode_resource(ResType_IRQ, b.data(), b.size(), rt) && rt.text == L"-6 (message signaled)", "msi");
        IO_DES io{};
        io.IOD_Alloc_Base = 0x3f8;
        io.IOD_Alloc_End = 0x3ff;
        b = bytes_of(io);
        check(decode_resource(ResType_IO, b.data(), b.size(), rt) && rt.text == L"0x03F8 - 0x03FF", "io");
        MEM_DES mem{};
        mem.MD_Alloc_Base = 0xF0000000;
        mem.MD_Alloc_End = 0xF0FFFFFF;
        b = bytes_of(mem);
        check(decode_resource(ResType_Mem, b.data(), b.size(), rt) && rt.start == 0xF0000000 && rt.kind == L"memory",
              "memory");
        DMA_DES dma{};
        dma.DD_Alloc_Chan = 3;
        b = bytes_of(dma);
        check(decode_resource(ResType_DMA, b.data(), b.size(), rt) && rt.text == L"channel 3", "dma");
        check(!decode_resource(ResType_IRQ, b.data(), 2, rt), "truncated refused");
    }

    {
        std::vector<TreeInput> in = {
            {L"ROOT", L"", L"root"},
            {L"PCI\\B", L"ROOT", L"b"},
            {L"PCI\\A", L"ROOT", L"a"},
            {L"USB\\X", L"pci\\a", L"x"},          // parent link is case-insensitive
            {L"ORPHAN", L"GONE", L"orphan"},
            {L"C1", L"C2", L"c1"},
            {L"C2", L"C1", L"c2"},
        };
        const auto o = tree_order(in);
        check(o.size() == in.size(), "every node placed once");
        check(o.size() >= 5 && o[0].index == 4 && o[1].index == 0 && o[2].index == 2 && o[3].index == 3
                  && o[3].depth == 2 && o[4].index == 1,
              "depth-first, siblings sorted");
        check(o[1].children == 2, "child count");
    }
}

int main()
{
    pure();

    auto present = enumerate(false);
    check(present.has_value() && present->size() > 20, "enumerate present");
    auto all = enumerate(true);
    check(all.has_value() && present && all->size() >= present->size(), "phantoms add, never remove");
    if (present && !present->empty()) {
        int problems = 0, hidden = 0, with_service = 0;
        const Device* pci = nullptr;
        for (const auto& d : *present) {
            if (d.problem) ++problems;
            if (d.hidden) ++hidden;
            if (!d.service.empty()) ++with_service;
            if (!pci && d.id.starts_with(L"PCI\\") && !d.service.empty()) pci = &d;
        }
        std::printf("devices %zu present, %zu with phantoms, %d problems, %d hidden, %d with a service\n",
                    present->size(), all ? all->size() : 0, problems, hidden, with_service);

        std::vector<TreeInput> t;
        for (const auto& d : *present) t.push_back({d.id, d.parent, d.name});
        const auto o = tree_order(t);
        int roots = 0;
        for (const auto& s : o) if (s.depth == 0) ++roots;
        std::printf("tree roots %d\n", roots);
        check(roots >= 1 && roots < int(present->size()) / 2, "tree is mostly connected");

        if (pci) {
            std::wprintf(L"sample %ls (%ls)\n", pci->name.c_str(), pci->id.c_str());
            auto props = properties(pci->id);
            check(props.has_value() && props->size() > 20, "properties");
            if (props) {
                bool named = false;
                for (const auto& p : *props) if (p.name == L"Device_InstanceId") named = true;
                check(named, "instance id property is named");
                std::printf("properties %zu\n", props->size());
            }
            auto res = resources(pci->id);
            check(res.has_value(), "resources");
            if (res) for (const auto& r : *res) std::wprintf(L"  %ls %ls\n", r.kind.c_str(), r.text.c_str());
            auto st = driver_stack(pci->id);
            check(st.has_value() && !st->drivers.empty(), "driver stack");
            if (st) for (const auto& e : st->drivers) std::wprintf(L"  %ls %ls %ls\n", e.role.c_str(), e.service.c_str(), e.image.c_str());
            auto drv = installed_driver(pci->id);
            check(drv.has_value(), "installed driver");
            if (drv) {
                std::wprintf(L"driver %ls %ls, %zu files\n", drv->inf_path.c_str(), drv->version.c_str(), drv->files.size());
                check(!drv->files.empty(), "driver files listed");
            }
        }
    }

    auto store = driver_store();
    check(store.has_value(), "driver store");
    if (store) {
        int with_catalog = 0;
        for (const auto& p : *store) if (!p.catalog.empty()) ++with_catalog;
        std::printf("store packages %zu, %d with catalog\n", store->size(), with_catalog);
    }

    Watcher w([](Watcher::Kind, std::wstring) {});
    check(w.active(), "notification registered");

    // Refusals that must happen before anything is touched.
    check(!remove_package(L"usb.inf", false).has_value(), "in-box package refused");
    check(!remove_package(L"..\\oem1.inf", false).has_value(), "path refused");

    std::printf(failures ? "%d failures\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
