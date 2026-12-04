// SPDX-License-Identifier: GPL-3.0-or-later
// Production add-on service extracted from misc.cpp. Command/result layouts retain its
// ScarletNX (GPL-3.0-or-later), Switchbrew and Ryubing (MIT) provenance.
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "services_internal.h"
#include <cstring>

namespace nxrt::services {
namespace {
using ipc::Handler;
using ipc::Request;
using ipc::Response;
using ipc::Service;
constexpr uint32_t kNoPurchase = res(164, 400), kNotConnected = res(110, 300);
constexpr uint64_t kBaseIdOffset = 0x1000;
struct Events { ServiceEvent changed, purchased; };
Events& events() { static Events value; return value; }

Handler refuse(uint32_t result, const char* name) {
    return [result, name](Request&, Response&) {
        NXLOG_W("aoc", "%s answered with 0x%X", name, result);
        return result;
    };
}
Handler control(const char* name) {
    return [name](Request&, Response&) -> uint32_t {
#ifdef _WIN32
        NXLOG_D("aoc", "%s accepted and ignored", name);
        return 0;
#else
        NXLOG_W("aoc", "%s unavailable in POSIX add-on backend", name);
        return kernel::kNotImplemented;
#endif
    };
}
std::shared_ptr<Service> purchase_manager() {
    return make_iface("IPurchaseEventManager", [](Service& s) {
        s.add_cmd(2, "GetPurchasedEventReadableHandle", [](Request&, Response& rsp) -> uint32_t {
            rsp.out_copy.push_back(events().purchased.new_handle());
            return 0;
        });
        s.add_cmd(3, "PopPurchasedProductInfo", refuse(kNoPurchase, "PopPurchasedProductInfo"));
        s.add_cmd(4, "PopPurchasedProductInfoWithUid", refuse(kNoPurchase, "PopPurchasedProductInfoWithUid"));
    });
}
std::shared_ptr<Service> contents_manager() {
    return make_iface("IContentsServiceManager", [](Service& s) {
        s.add_cmd(0, "RequestContentsAuthorizationToken", refuse(kNotConnected, "RequestContentsAuthorizationToken"));
    });
}
std::shared_ptr<Service> manager(AddOnContentInventory inventory) {
    return make_iface("IAddOnContentManager", [inventory](Service& s) {
        const Handler status = [inventory](Request&, Response&) -> uint32_t {
            if (inventory == AddOnContentInventory::Empty) return 0;
            NXLOG_W("aoc", "add-on inventory port policy unknown; mount status refused");
            return kernel::kNotImplemented;
        };
        const Handler count = [status](Request& req, Response& rsp) -> uint32_t {
#ifndef _WIN32
            const auto result = status(req, rsp);
            if (result) return result;
#else
            (void)req;
            (void)status;
#endif
            rsp.push<int32_t>(0);
            return 0;
        };
        const Handler list = [count](Request& req, Response& rsp) -> uint32_t {
#ifdef _WIN32
            const auto buffer = req.out_buf(0);
            if (buffer.addr && buffer.size) std::memset(buf_mut(buffer), 0, static_cast<size_t>(buffer.size));
#endif
            return count(req, rsp);
        };
        s.add_cmd(0, "CountAddOnContentByApplicationId", count);
        s.add_cmd(1, "ListAddOnContentByApplicationId", list);
        s.add_cmd(2, "CountAddOnContent", count);
        s.add_cmd(3, "ListAddOnContent", list);
        s.add_cmd(4, "GetAddOnContentBaseIdByApplicationId", [](Request& req, Response& rsp) -> uint32_t {
            rsp.push<uint64_t>(req.arg<uint64_t>(0) + kBaseIdOffset);
            return 0;
        });
        s.add_cmd(5, "GetAddOnContentBaseId", [](Request&, Response& rsp) -> uint32_t {
            rsp.push<uint64_t>(profile().program_id + kBaseIdOffset);
            return 0;
        });
        s.add_cmd(6, "PrepareAddOnContentByApplicationId", control("PrepareAddOnContentByApplicationId"));
        s.add_cmd(7, "PrepareAddOnContent", control("PrepareAddOnContent"));
        const Handler event = [](Request&, Response& rsp) -> uint32_t {
            rsp.out_copy.push_back(events().changed.new_handle());
            return 0;
        };
        s.add_cmd(8, "GetAddOnContentListChangedEvent", event);
        s.add_cmd(9, "GetAddOnContentLostErrorCode", [](Request&, Response& rsp) -> uint32_t {
            rsp.push<uint64_t>(0);
            return 0;
        });
        s.add_cmd(10, "GetAddOnContentListChangedEventWithProcessId", event);
        s.add_cmd(11, "NotifyMountAddOnContent", control("NotifyMountAddOnContent"));
        s.add_cmd(12, "NotifyUnmountAddOnContent", control("NotifyUnmountAddOnContent"));
        s.add_cmd(13, "IsAddOnContentMountedForDebug", [](Request&, Response& rsp) -> uint32_t {
            rsp.push<uint8_t>(0);
            return 0;
        });
#ifdef _WIN32
        s.add_cmd(50, "CheckAddOnContentMountStatus", control("CheckAddOnContentMountStatus"));
#else
        s.add_cmd(50, "CheckAddOnContentMountStatus", status);
#endif
        const Handler purchase = [](Request&, Response& rsp) -> uint32_t { rsp.push_object(purchase_manager()); return 0; };
        s.add_cmd(100, "CreateEcPurchasedEventManager", purchase);
        s.add_cmd(101, "CreatePermanentEcPurchasedEventManager", purchase);
        s.add_cmd(110, "CreateContentsServiceManager", [](Request&, Response& rsp) -> uint32_t {
            rsp.push_object(contents_manager());
            return 0;
        });
        s.add_cmd(200, "SetRequiredAddOnContentsOnContentsAvailabilityTransition",
                  control("SetRequiredAddOnContentsOnContentsAvailabilityTransition"));
    });
}
}
void register_aoc_service(AddOnContentInventory inventory) {
    NXLOG_I("aoc", "add-on inventory port/user policy=%s; no content or purchase source mounted",
            inventory == AddOnContentInventory::Empty ? "explicitly empty, never mounted" : "unknown");
    add("aoc:u", [inventory] { return manager(inventory); });
}
void aoc_reset() {
    events().changed.clear();
    events().purchased.clear();
}
}
