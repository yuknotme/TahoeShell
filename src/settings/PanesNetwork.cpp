// Wi-Fi, Bluetooth, Сеть — по Mac пользователя [M] s2, s7; всё — настоящие настройки Windows
#include "core/Log.h"
#include "settings/PrefsBuild.h"
#include "core/Lang.h"
#include "settings/WinSettings.h"

#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <netfw.h>
#include <ras.h>
#include <raserror.h>
#include <wininet.h>
#include <wlanapi.h>
#include <ws2tcpip.h>

#include <atomic>
#include <memory>
#include <thread>
#pragma comment(lib, "wininet")

namespace tahoe::prefs {

using namespace b;

namespace {

// ───────────────────────────── адаптеры ─────────────────────────────

struct Adapter {
    std::wstring name, desc;
    IFTYPE type = 0;
    bool up = false;
    std::wstring ipv4, mask, gateway, dns, mac, ipv6;
    uint64_t speed = 0;
    bool dhcp = false;
    ULONG index = 0;
};

std::wstring addrText(const SOCKADDR* sa) {
    wchar_t buf[64] = {};
    if (sa->sa_family == AF_INET) InetNtopW(AF_INET, &((const sockaddr_in*)sa)->sin_addr, buf, 64);
    else if (sa->sa_family == AF_INET6) InetNtopW(AF_INET6, &((const sockaddr_in6*)sa)->sin6_addr, buf, 64);
    return buf;
}

std::vector<Adapter> adapters() {
    std::vector<Adapter> out;
    ULONG size = 32 * 1024;
    std::vector<uint8_t> buf(size);
    auto* aa = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS, nullptr, aa, &size);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        aa = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS, nullptr, aa, &size);
    }
    if (r != NO_ERROR) return out;
    for (auto* a = aa; a; a = a->Next) {
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->IfType == IF_TYPE_TUNNEL) continue;
        Adapter ad;
        ad.name = a->FriendlyName;
        ad.desc = a->Description;
        // Служебные адаптеры Windows, которых не показывают и её «Сетевые подключения»: Wi-Fi Direct («Подключение по
        // локальной сети* 9»), коммутатор Hyper-V, отладка ядра, WAN Miniport
        {
            const std::wstring d = toLower(ad.desc);
            if (d.find(L"wi-fi direct") != std::wstring::npos || d.find(L"hyper-v") != std::wstring::npos ||
                d.find(L"kernel debug") != std::wstring::npos || d.find(L"wan miniport") != std::wstring::npos)
                continue;
        }
        // Виртуальные адаптеры (Hyper-V, VPN-драйверы, «Kernel Debug») — в «Других службах»
        ad.type = a->IfType;
        ad.up = a->OperStatus == IfOperStatusUp;
        ad.index = a->IfIndex;
        ad.speed = a->TransmitLinkSpeed;
        ad.dhcp = (a->Flags & IP_ADAPTER_DHCP_ENABLED) != 0;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            if (u->Address.lpSockaddr->sa_family == AF_INET && ad.ipv4.empty()) {
                ad.ipv4 = addrText(u->Address.lpSockaddr);
                ULONG m = 0;
                ConvertLengthToIpv4Mask(u->OnLinkPrefixLength, &m);
                in_addr ia{};
                ia.S_un.S_addr = m;
                wchar_t mb[32] = {};
                InetNtopW(AF_INET, &ia, mb, 32);
                ad.mask = mb;
            } else if (u->Address.lpSockaddr->sa_family == AF_INET6 && ad.ipv6.empty()) {
                ad.ipv6 = addrText(u->Address.lpSockaddr);
            }
        }
        for (auto* g = a->FirstGatewayAddress; g; g = g->Next)
            if (g->Address.lpSockaddr->sa_family == AF_INET) {
                ad.gateway = addrText(g->Address.lpSockaddr);
                break;
            }
        for (auto* d = a->FirstDnsServerAddress; d; d = d->Next) {
            if (!ad.dns.empty()) ad.dns += L", ";
            ad.dns += addrText(d->Address.lpSockaddr);
        }
        wchar_t mac[32] = {};
        for (ULONG i = 0; i < a->PhysicalAddressLength && i < 8; ++i)
            swprintf_s(mac + wcslen(mac), 32 - wcslen(mac), i ? L":%02X" : L"%02X", a->PhysicalAddress[i]);
        ad.mac = mac;
        out.push_back(ad);
    }
    return out;
}

bool virtualAdapter(const Adapter& a) {
    const std::wstring d = toLower(a.desc);
    for (const wchar_t* k : {L"virtual", L"hyper-v", L"vmware", L"virtualbox", L"wan miniport", L"bluetooth", L"tap-", L"wireguard", L"radmin",
                             L"loopback", L"kernel debug", L"vpn"})
        if (d.find(k) != std::wstring::npos) return true;
    return false;
}

Icon adapterIcon(const Adapter& a) {
    if (a.type == IF_TYPE_IEEE80211) return apple("Wi-Fi.appex", icon("wifi", tint::blue, 0.58f));
    return apple("type:com.apple.graphic-icon.ethernet", Icon::sym("tahoe.ethernet", Color{0.56f, 0.56f, 0.58f, 1}, Color{1, 1, 1, 1}, 0.56f)); // «‹···›» [M] s2
}

std::wstring speedText(uint64_t bps) {
    if (!bps || bps == (uint64_t)-1) return L"";
    if (bps >= 1000000000ull) return lang::trf(L"{0} Гбит/с", {std::to_wstring(bps / 1000000000ull)});
    return lang::trf(L"{0} Мбит/с", {std::to_wstring(bps / 1000000ull)});
}

// ───────────────────────────── брандмауэр ─────────────────────────────

struct Firewall {
    bool ok = false;
    bool profile[3] = {}; // домен, частная, общедоступная
    long current = 0;
};

Firewall firewall() {
    Firewall f;
    ComPtr<INetFwPolicy2> pol;
    if (FAILED(CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pol)))) return f;
    f.ok = true;
    pol->get_CurrentProfileTypes(&f.current);
    const NET_FW_PROFILE_TYPE2 types[3] = {NET_FW_PROFILE2_DOMAIN, NET_FW_PROFILE2_PRIVATE, NET_FW_PROFILE2_PUBLIC};
    for (int i = 0; i < 3; ++i) {
        VARIANT_BOOL on = VARIANT_FALSE;
        pol->get_FirewallEnabled(types[i], &on);
        f.profile[i] = on != VARIANT_FALSE;
    }
    return f;
}

bool firewallActive(const Firewall& f) {
    if (!f.ok) return false;
    const NET_FW_PROFILE_TYPE2 types[3] = {NET_FW_PROFILE2_DOMAIN, NET_FW_PROFILE2_PRIVATE, NET_FW_PROFILE2_PUBLIC};
    for (int i = 0; i < 3; ++i)
        if ((f.current & types[i]) && f.profile[i]) return true;
    return false;
}

// ───────────────────────────── VPN ─────────────────────────────

struct Vpn {
    std::wstring name;
    bool connected = false;
};

std::vector<Vpn> vpns() {
    std::vector<Vpn> out;
    DWORD size = 0, count = 0;
    RasEnumEntriesW(nullptr, nullptr, nullptr, &size, &count);
    if (!count) return out;
    std::vector<RASENTRYNAMEW> names(count);
    names[0].dwSize = sizeof(RASENTRYNAMEW);
    size = (DWORD)(names.size() * sizeof(RASENTRYNAMEW));
    if (RasEnumEntriesW(nullptr, nullptr, names.data(), &size, &count) != ERROR_SUCCESS) return out;
    std::vector<RASCONNW> conns(16);
    conns[0].dwSize = sizeof(RASCONNW);
    DWORD csize = (DWORD)(conns.size() * sizeof(RASCONNW)), ccount = 0;
    RasEnumConnectionsW(conns.data(), &csize, &ccount);
    for (DWORD i = 0; i < count; ++i) {
        Vpn v;
        v.name = names[i].szEntryName;
        for (DWORD j = 0; j < ccount; ++j)
            if (v.name == conns[j].szEntryName) v.connected = true;
        out.push_back(v);
    }
    return out;
}

// ───────────────────────────── Wi-Fi ─────────────────────────────

std::wstring xmlEscape(const std::wstring& s) {
    std::wstring o;
    for (wchar_t c : s) {
        if (c == L'&') o += L"&amp;";
        else if (c == L'<') o += L"&lt;";
        else if (c == L'>') o += L"&gt;";
        else if (c == L'"') o += L"&quot;";
        else o += c;
    }
    return o;
}

// [≈] Сколько ждать исхода подключения по паролю: обычно 2–10 с (ассоциация, рукопожатие, DHCP идёт уже после
// «connection_complete»); 30 с — с запасом на медленную точку доступа
constexpr DWORD kWifiConnectWaitMs = 30000;

// Исход WlanConnect (он асинхронный): «connection_complete» с кодом причины для нашего профиля — из потока WLAN
struct WifiAttempt {
    std::wstring profile;
    GUID iface{};
    HANDLE done = nullptr;          // событие: исход известен
    std::atomic<bool> ok{false};
};

void CALLBACK onWifiAttempt(PWLAN_NOTIFICATION_DATA data, PVOID ctx) {
    if (!data || data->NotificationSource != WLAN_NOTIFICATION_SOURCE_ACM ||
        data->NotificationCode != wlan_notification_acm_connection_complete || !data->pData)
        return;
    auto* a = static_cast<WifiAttempt*>(ctx);
    const auto* cn = static_cast<const WLAN_CONNECTION_NOTIFICATION_DATA*>(data->pData);
    if (data->InterfaceGuid != a->iface || a->profile != cn->strProfileName) return;
    a->ok = cn->wlanReasonCode == WLAN_REASON_CODE_SUCCESS;
    SetEvent(a->done);
}

// Подключиться к защищённой сети по паролю: временный профиль Personal (как «Подключиться» в Windows). Тип защиты — из
// списка сетей Windows: раньше всегда WPA2-PSK/AES, и к сети только с WPA3 подключиться было нельзя
bool connectWithPassword(const WifiNetwork& n, const std::wstring& password) {
    HANDLE h = nullptr;
    DWORD ver = 0;
    if (WlanOpenHandle(2, nullptr, &ver, &h) != ERROR_SUCCESS) return false;
    const wchar_t* auth = L"WPA2PSK";
    const wchar_t* cipher = L"AES";
    PWLAN_AVAILABLE_NETWORK_LIST list = nullptr;
    if (WlanGetAvailableNetworkList(h, &n.iface, 0, nullptr, &list) == ERROR_SUCCESS && list) {
        for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
            const WLAN_AVAILABLE_NETWORK& an = list->Network[i];
            if (widen(std::string((const char*)an.dot11Ssid.ucSSID, an.dot11Ssid.uSSIDLength)) != n.ssid) continue;
            // 9 — DOT11_AUTH_ALGO_WPA3_SAE (в старых SDK константы нет); WPA2/WPA3 вместе Windows отдаёт как RSNA_PSK
            if ((int)an.dot11DefaultAuthAlgorithm == 9) auth = L"WPA3SAE";
            else if (an.dot11DefaultAuthAlgorithm == DOT11_AUTH_ALGO_WPA_PSK) auth = L"WPAPSK";
            if (an.dot11DefaultCipherAlgorithm == DOT11_CIPHER_ALGO_TKIP) cipher = L"TKIP";
            break;
        }
        WlanFreeMemory(list);
    }
    const std::wstring name = xmlEscape(n.ssid);
    const std::wstring xml =
        L"<?xml version=\"1.0\"?><WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\"><name>" + name +
        L"</name><SSIDConfig><SSID><name>" + name +
        L"</name></SSID></SSIDConfig><connectionType>ESS</connectionType><connectionMode>auto</connectionMode><MSM><security><authEncryption>"
        L"<authentication>" + auth + L"</authentication><encryption>" + cipher + L"</encryption><useOneX>false</useOneX></authEncryption><sharedKey>"
        L"<keyType>passPhrase</keyType><protected>false</protected><keyMaterial>" +
        xmlEscape(password) + L"</keyMaterial></sharedKey></security></MSM></WLANProfile>";
    DWORD reason = 0;
    if (WlanSetProfile(h, &n.iface, 0, xml.c_str(), nullptr, TRUE, nullptr, &reason) != ERROR_SUCCESS) {
        WlanCloseHandle(h, nullptr);
        return false;
    }
    // Исход — по уведомлению; подписка до WlanConnect, иначе быстрый ответ можно пропустить
    auto attempt = std::make_shared<WifiAttempt>();
    attempt->profile = n.ssid;
    attempt->iface = n.iface;
    attempt->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const bool watching = attempt->done &&
                          WlanRegisterNotification(h, WLAN_NOTIFICATION_SOURCE_ACM, TRUE, onWifiAttempt, attempt.get(), nullptr, nullptr) == ERROR_SUCCESS;
    WLAN_CONNECTION_PARAMETERS p{};
    p.wlanConnectionMode = wlan_connection_mode_profile;
    p.strProfile = n.ssid.c_str();
    p.dot11BssType = dot11_BSS_type_infrastructure;
    const bool started = WlanConnect(h, &n.iface, &p, nullptr) == ERROR_SUCCESS;
    if (!started || !watching) {
        if (watching) WlanRegisterNotification(h, WLAN_NOTIFICATION_SOURCE_NONE, TRUE, nullptr, nullptr, nullptr, nullptr);
        if (!started) WlanDeleteProfile(h, &n.iface, n.ssid.c_str(), nullptr);
        WlanCloseHandle(h, nullptr);
        if (attempt->done) CloseHandle(attempt->done);
        return started;
    }
    // Ждём исхода в фоне (не в потоке окна). Не подключилось (неверный пароль) — только что созданный профиль удаляется:
    // раньше он оставался с неверным паролем и «подключаться автоматически», сеть становилась «известной», и ввести
    // пароль заново было нельзя, пока её не удалить из списка
    std::thread([h, attempt] {
        const bool answered = WaitForSingleObject(attempt->done, kWifiConnectWaitMs) == WAIT_OBJECT_0;
        WlanRegisterNotification(h, WLAN_NOTIFICATION_SOURCE_NONE, TRUE, nullptr, nullptr, nullptr, nullptr);
        bool ok = answered && attempt->ok;
        if (!answered) {
            // Ответа нет — смотрим, подключён ли интерфейс к нашему профилю
            DWORD size = 0;
            PWLAN_CONNECTION_ATTRIBUTES attr = nullptr;
            if (WlanQueryInterface(h, &attempt->iface, wlan_intf_opcode_current_connection, nullptr, &size, reinterpret_cast<void**>(&attr),
                                   nullptr) == ERROR_SUCCESS &&
                attr) {
                ok = attr->isState == wlan_interface_state_connected && attempt->profile == attr->strProfileName;
                WlanFreeMemory(attr);
            }
        }
        if (!ok) WlanDeleteProfile(h, &attempt->iface, attempt->profile.c_str(), nullptr);
        TLOG("wifi: password connect %s%s", ok ? "ok" : "failed - profile removed", answered ? "" : " (no answer)");
        WlanCloseHandle(h, nullptr); // ждёт, пока выйдет уведомление, — после него attempt никто не трогает
        CloseHandle(attempt->done);
    }).detach();
    return true;
}

std::vector<std::wstring> savedProfiles(GUID& iface) {
    std::vector<std::wstring> out;
    HANDLE h = nullptr;
    DWORD ver = 0;
    if (WlanOpenHandle(2, nullptr, &ver, &h) != ERROR_SUCCESS) return out;
    PWLAN_INTERFACE_INFO_LIST ifs = nullptr;
    if (WlanEnumInterfaces(h, nullptr, &ifs) == ERROR_SUCCESS && ifs && ifs->dwNumberOfItems) {
        iface = ifs->InterfaceInfo[0].InterfaceGuid;
        PWLAN_PROFILE_INFO_LIST pl = nullptr;
        if (WlanGetProfileList(h, &iface, nullptr, &pl) == ERROR_SUCCESS && pl) {
            for (DWORD i = 0; i < pl->dwNumberOfItems; ++i) out.push_back(pl->ProfileInfo[i].strProfileName);
            WlanFreeMemory(pl);
        }
    }
    if (ifs) WlanFreeMemory(ifs);
    WlanCloseHandle(h, nullptr);
    return out;
}

void adapterSheet(const Ctx& c, const Adapter& a) {
    Sheet s;
    s.title = a.name;
    std::vector<Row> rows = {info("ad.status", L"Состояние", a.up ? L"Подключено" : L"Не подключено"), info("ad.ip", L"IP-адрес", a.ipv4),
                             info("ad.mask", L"Маска подсети", a.mask), info("ad.router", L"Маршрутизатор", a.gateway), info("ad.dns", L"DNS-серверы", a.dns),
                             info("ad.mac", L"MAC-адрес", a.mac), info("ad.dhcp", L"Настройка IPv4", a.dhcp ? L"Через DHCP" : L"Вручную")};
    if (!a.ipv6.empty()) rows.push_back(info("ad.ip6", L"IPv6-адрес", a.ipv6));
    if (!speedText(a.speed).empty()) rows.push_back(info("ad.speed", L"Скорость", speedText(a.speed)));
    s.groups.push_back(group(rows));
    s.buttons = {{L"Свойства адаптера…", [c] { c.open(L"ncpa.cpl"); }}, {L"Готово", {}, true, true}};
    c.sheet(std::move(s));
}

} // namespace

void registerNetworkPanes(Registry& r) {
    // ───────────── Wi-Fi [M] s2, s7 ─────────────
    r.page("wifi", [](const Ctx& c) {
        const ConnectivityState st = c.net().state();
        Page p;
        p.title = L"Wi-Fi";
        p.toolbarTitleAlways = true;
        p.helpUri = L"https://support.microsoft.com/windows/connect-to-a-wi-fi-network-in-windows";
        Row hdr;
        hdr.kind = Kind::HeaderRow;
        hdr.id = "wifi.header";
        hdr.title = L"Wi-Fi";
        hdr.icon = apple("Wi-Fi.appex", icon("wifi", tint::blue, 0.58f));
        hdr.desc = L"Настройте Wi-Fi, чтобы подключать компьютер к интернету по беспроводной сети. Включите Wi-Fi, затем выберите сеть для подключения.";
        hdr.link = L"Подробнее…";
        hdr.linkAction = [c] { c.open(L"https://support.microsoft.com/windows/connect-to-a-wi-fi-network-in-windows"); };
        hdr.enabled = st.hasWifi;
        hdr.get = [st] { return st.wifiOn; };
        hdr.set = [c](bool on) {
            c.net().setWifi(on);
            c.refresh();
        };
        std::vector<Row> top{hdr};
        if (!st.hasWifi) {
            top.push_back(status("wifi.none", L"Адаптер Wi-Fi не найден", c.win->C().statusOff));
        } else if (!st.wifiOn) {
            top.push_back(status("wifi.off", L"Сеть Wi-Fi выключена", c.win->C().statusOff, L"Подробнее…", [c] {
                for (const Adapter& a : adapters())
                    if (a.type == IF_TYPE_IEEE80211) adapterSheet(c, a);
            }));
        } else if (!st.ssid.empty()) {
            top.push_back(status("wifi.on", lang::trf(L"{0} — подключено", {st.ssid}), c.win->C().statusOn, L"Подробнее…", [c] {
                for (const Adapter& a : adapters())
                    if (a.type == IF_TYPE_IEEE80211) adapterSheet(c, a);
            }));
        } else {
            top.push_back(status("wifi.idle", L"Нет подключения", c.win->C().statusWarn, L"Подробнее…", [c] {
                for (const Adapter& a : adapters())
                    if (a.type == IF_TYPE_IEEE80211) adapterSheet(c, a);
            }));
        }
        p.groups.push_back(group(top));
        if (st.hasWifi && st.wifiOn) {
            DeviceLists& dl = c.devices();
            std::vector<WifiNetwork> nets = dl.wifi();
            static ULONGLONG asked = 0;
            if (GetTickCount64() - asked > 8000) {
                asked = GetTickCount64();
                dl.request(DeviceLists::WiFi);
            }
            // Известные — сохранённые профили Windows (по имени профиля или сети); подключённая — уже в первой группе
            GUID iface{};
            const std::vector<std::wstring> saved = savedProfiles(iface);
            auto isKnown = [&saved](const WifiNetwork& n) {
                if (!n.profile.empty()) return true;
                for (const std::wstring& s : saved)
                    if (s == n.ssid) return true;
                return false;
            };
            std::vector<Row> known, other;
            // Windows отдаёт сеть с профилем двумя записями (с именем профиля и без): подключённая — только в первой
            // группе (обе её записи), остальные — по одной строке
            std::set<std::wstring> seen;
            for (const WifiNetwork& n : nets)
                if (n.connected) seen.insert(n.ssid);
            if (!st.ssid.empty()) seen.insert(st.ssid);
            for (const WifiNetwork& n : nets) {
                if (n.ssid.empty() || !seen.insert(n.ssid).second) continue;
                Row row;
                row.kind = Kind::Nav;
                row.id = "wifi.net." + narrow(n.ssid);
                row.title = n.ssid;
                row.chevron = false;
                // [M] справа — замок (если защищена) и веер Wi-Fi по силе сигнала
                if (n.secured) row.trailing.push_back("lock.fill");
                row.trailing.push_back(n.signal > 66 ? "tahoe.wifi3" : n.signal > 33 ? "tahoe.wifi2" : "tahoe.wifi1");
                const bool knownNet = isKnown(n);
                // Подключение — по профилю Windows: у записи без имени профиля это сохранённый профиль с именем сети
                WifiNetwork viaProfile = n;
                if (knownNet && viaProfile.profile.empty()) viaProfile.profile = n.ssid;
                if (knownNet) {
                    // «⋯» — меню сети, как у Mac: подключиться, забыть
                    row.info = true;
                    row.infoSymbol = "ellipsis.circle";
                    const std::wstring prof = viaProfile.profile;
                    row.infoAction = [c, n = viaProfile, prof, iface] {
                        POINT at;
                        GetCursorPos(&at);
                        c.win->popupMenu({opt("connect", L"Подключиться"), opt("forget", L"Удалить из списка…", true)}, "",
                                         [c, n, prof, iface](const std::string& k) {
                                             if (k == "connect" && !win::sandboxBlocks(L"подключение к Wi-Fi: " + n.ssid)) c.devices().connectWifi(n);
                                             if (k == "forget")
                                                 c.alert(lang::trf(L"Удалить сеть {0} из списка?", {lang::quoted(n.ssid)}), L"Компьютер больше не будет подключаться к ней сам.",
                                                         {{L"Отменить", {}, false, true}, {L"Удалить", [prof, iface] {
                                                               HANDLE h = nullptr;
                                                               DWORD ver = 0;
                                                               if (WlanOpenHandle(2, nullptr, &ver, &h) == ERROR_SUCCESS) {
                                                                   WlanDeleteProfile(h, &iface, prof.c_str(), nullptr);
                                                                   WlanCloseHandle(h, nullptr);
                                                               }
                                                           }, true}});
                                         },
                                         at);
                    };
                }
                row.action = [c, n = viaProfile] {
                    if (n.connected) return;
                    if (!n.profile.empty() || !n.secured) {
                        if (!win::sandboxBlocks(L"подключение к Wi-Fi: " + n.ssid)) c.devices().connectWifi(n);
                        return;
                    }
                    // Защищённая сеть без профиля — лист с паролем [M]: поле пароля в фокусе сразу, «Показать пароль»
                    auto pass = std::make_shared<std::wstring>();
                    auto show = std::make_shared<bool>(false);
                    Sheet s;
                    s.title = lang::trf(L"Сеть Wi-Fi {0} требует пароль WPA2", {lang::quoted(n.ssid)});
                    Row f;
                    f.kind = Kind::Field;
                    f.id = "wifi.password";
                    f.title = L"Пароль";
                    f.placeholder = L"пароль";
                    f.secure = true; // точки вместо букв (ui/TextEdit.h)
                    f.reveal = [show] { return *show; };
                    f.text = [pass] { return *pass; };
                    f.setText = [pass](const std::wstring& t) { *pass = t; };
                    s.groups.push_back(group({f, check("wifi.showPassword", L"Показать пароль", [show] { return *show; },
                                                       [show](bool v) { *show = v; })}));
                    s.buttons = {{L"Отменить", {}, false, true}, {L"Подключиться", [n, pass, c] {
                                      if (!connectWithPassword(n, *pass))
                                          c.alert(L"Не удалось подключиться", L"Проверьте пароль и попробуйте снова.", {{L"OK", {}, true, true}});
                                  }, true}};
                    c.sheet(std::move(s));
                };
                (knownNet ? known : other).push_back(row);
            }
            if (!known.empty()) p.groups.push_back(group(known, L"Известные сети"));
            if (!other.empty()) p.groups.push_back(group(other, L"Другие сети"));
        }
        p.buttons.push_back(footer(L"Дополнительно…", [c] {
            // Известные сети: забыть сеть (как «Удалить из списка» на Mac)
            GUID iface{};
            const std::vector<std::wstring> profiles = savedProfiles(iface);
            Sheet s;
            s.title = L"Известные сети";
            std::vector<Row> rows;
            for (const std::wstring& pr : profiles) {
                rows.push_back(button("wifi.known." + narrow(pr), pr, L"Забыть…", [c, pr, iface] {
                    c.alert(lang::trf(L"Забыть сеть {0}?", {lang::quoted(pr)}), L"Компьютер больше не будет подключаться к ней сам.",
                            {{L"Отменить", {}, false, true}, {L"Забыть", [pr, iface] {
                                  HANDLE h = nullptr;
                                  DWORD ver = 0;
                                  if (WlanOpenHandle(2, nullptr, &ver, &h) == ERROR_SUCCESS) {
                                      WlanDeleteProfile(h, &iface, pr.c_str(), nullptr);
                                      WlanCloseHandle(h, nullptr);
                                  }
                              }, true}});
                }));
            }
            if (rows.empty()) rows.push_back(text("wifi.known.none", L"Нет сохранённых сетей."));
            s.groups.push_back(group(rows));
            s.buttons = {{L"Готово", {}, true, true}};
            c.sheet(std::move(s));
        }));
        return p;
    });

    // ───────────── Bluetooth [M] s2 ─────────────
    r.page("bluetooth", [](const Ctx& c) {
        const ConnectivityState st = c.net().state();
        Page p;
        p.title = L"Bluetooth";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:bluetooth";
        Row hdr;
        hdr.kind = Kind::HeaderRow;
        hdr.id = "bt.header";
        hdr.title = L"Bluetooth";
        hdr.icon.type = Icon::Type::Bluetooth;
        hdr.icon.tint = tint::blue;
        hdr.icon.apple = L"Bluetooth.appex";
        hdr.desc = L"Подключайтесь к аксессуарам для стриминга музыки, ввода текста, игр и многого другого.";
        hdr.link = L"Подробнее…";
        hdr.linkAction = [c] { c.open(L"https://support.microsoft.com/windows/pair-a-bluetooth-device-in-windows"); };
        hdr.enabled = st.hasBluetooth;
        hdr.get = [st] { return st.bluetoothOn; };
        hdr.set = [c](bool on) {
            c.net().setBluetooth(on);
            c.refresh();
        };
        std::vector<Row> top{hdr};
        if (!st.hasBluetooth) top.push_back(text("bt.none", L"Адаптер Bluetooth не найден."));
        else if (!st.bluetoothOn) top.push_back(text("bt.uses", L"Обмен с устройствами поблизости и «Связь с телефоном» используют Bluetooth."));
        p.groups.push_back(group(top));
        if (st.hasBluetooth && st.bluetoothOn) {
            DeviceLists& dl = c.devices();
            static ULONGLONG asked = 0;
            if (GetTickCount64() - asked > 5000) {
                asked = GetTickCount64();
                dl.request(DeviceLists::Bluetooth);
            }
            std::vector<Row> rows;
            for (const BluetoothDevice& d : dl.bluetooth()) {
                Row row = nav("bt.dev." + narrow(d.name), d.name, Icon::sym(d.symbol.empty() ? "dot.radiowaves.left.and.right" : d.symbol.c_str(),
                                                                            Color{0.56f, 0.56f, 0.58f, 1}, Color{1, 1, 1, 1}, 0.56f), {});
                row.subtitle = d.connected ? L"Подключено" : L"Не подключено";
                row.statusColor = d.connected ? c.win->C().statusOn : Color{0, 0, 0, 0};
                row.info = true;
                row.action = [c] { c.openWindows(L"ms-settings:bluetooth"); };
                // «ⓘ» — сведения об устройстве. Подключение, отключение и удаление пары — в «Параметрах» Windows
                // (у Windows нет открытого способа подключить любое устройство из другой программы)
                row.infoAction = [c, d] {
                    Sheet s;
                    s.title = d.name;
                    std::vector<Row> rows2{info("bt.i.kind", L"Тип", d.kind), info("bt.i.state", L"Состояние", d.connected ? L"Подключено" : L"Не подключено"),
                                           info("bt.i.addr", L"Адрес", d.address)};
                    if (!d.lastUsed.empty()) rows2.push_back(info("bt.i.used", L"Последнее подключение", d.lastUsed));
                    s.groups.push_back(group(rows2));
                    s.groups.push_back(group({button("bt.i.manage", L"Подключение и удаление", L"Открыть в Параметрах Windows…",
                                                     [c] { c.openWindows(L"ms-settings:bluetooth"); })}));
                    s.buttons.push_back({L"Готово", {}, true, true});
                    c.sheet(std::move(s));
                };
                rows.push_back(row);
            }
            if (rows.empty()) rows.push_back(text("bt.nodev", L"Нет сопряжённых устройств."));
            p.groups.push_back(group(rows, L"Мои устройства"));
            p.groups.push_back(group({button("bt.add", L"Устройства поблизости", L"Добавить устройство…", [c] {
                wchar_t sys[MAX_PATH];
                GetSystemDirectoryW(sys, MAX_PATH);
                c.open(std::wstring(sys) + L"\\DevicePairingWizard.exe");
            })}));
        }
        p.buttons.push_back(footer(L"Дополнения…", [c] { c.open(L"control.exe", L"bthprops.cpl"); }));
        return p;
    });

    // ───────────── Сеть [M] s2 ─────────────
    r.page("network", [](const Ctx& c) {
        Page p;
        p.title = L"Сеть";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:network-status";
        std::vector<Adapter> list = adapters();
        std::vector<Row> main, other;
        for (const Adapter& a : list) {
            Row row = nav("net." + narrow(a.name), a.name, adapterIcon(a), "network/adapter:" + std::to_string(a.index));
            row.subtitle = a.up ? L"Подключено" : L"Не подключено";
            row.statusColor = a.up ? c.win->C().statusOn : c.win->C().statusOff;
            (virtualAdapter(a) || !a.up ? other : main).push_back(row);
        }
        for (Row& row : main) p.groups.push_back(group({row}));
        const Firewall fw = firewall();
        Row fwRow = nav("net.firewall", L"Брандмауэр", apple("type:com.apple.graphic-icon.network.firewall", icon("firewall.fill", tint::orange, 0.6f)),
                        "network/firewall");
        fwRow.subtitle = firewallActive(fw) ? L"Активно" : L"Выключен";
        fwRow.statusColor = firewallActive(fw) ? c.win->C().statusOn : c.win->C().statusOff;
        p.groups.push_back(group({fwRow}));
        for (const Vpn& v : vpns()) {
            Row row = nav("net.vpn." + narrow(v.name), v.name, apple("VPN.appex", icon("lock.shield.fill", tint::blue, 0.58f)), {});
            row.subtitle = v.connected ? L"Подключено" : L"Не подключено";
            row.statusColor = v.connected ? c.win->C().statusOn : c.win->C().statusOff;
            row.action = [c, v] { c.open(L"rasphone.exe", L"-d \"" + v.name + L"\""); };
            other.insert(other.begin(), row);
        }
        Row proxy = nav("net.proxy", L"Прокси-сервер", icon("network", tint::gray, 0.58f), "network/proxy");
        proxy.subtitle = win::regDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings", L"ProxyEnable", 0)
                             ? L"Используется"
                             : L"Не используется";
        other.push_back(proxy);
        p.groups.push_back(group(other, L"Другие службы"));
        FooterButton more;
        more.title = L"···";
        more.menu = {opt("ncpa", L"Сетевые подключения…"), opt("adv", L"Дополнительные сетевые параметры…"), opt("vpn", L"Добавить VPN-подключение…")};
        more.choose = [c](const std::string& k) {
            if (k == "ncpa") c.open(L"ncpa.cpl");
            else if (k == "adv") c.openWindows(L"ms-settings:network-advancedsettings");
            else c.openWindows(L"ms-settings:network-vpn");
        };
        p.buttons.push_back(more);
        return p;
    });
    r.page("network/adapter", [](const Ctx& c) {
        const ULONG index = (ULONG)std::strtoul(c.param().c_str(), nullptr, 10);
        Page p;
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:network-status";
        for (const Adapter& a : adapters()) {
            if (a.index != index) continue;
            p.title = a.name;
            Row st = status("ad.state", a.up ? L"Подключено" : L"Не подключено", a.up ? c.win->C().statusOn : c.win->C().statusOff);
            p.groups.push_back(group({st, info("ad.desc", L"Адаптер", a.desc)}));
            std::vector<Row> rows = {info("ad.ip", L"IP-адрес", a.ipv4.empty() ? L"—" : a.ipv4), info("ad.mask", L"Маска подсети", a.mask),
                                     info("ad.router", L"Маршрутизатор", a.gateway), info("ad.dhcp", L"Настройка IPv4", a.dhcp ? L"Через DHCP" : L"Вручную")};
            if (!a.ipv6.empty()) rows.push_back(info("ad.ip6", L"IPv6-адрес", a.ipv6));
            p.groups.push_back(group(rows, L"TCP/IP"));
            p.groups.push_back(group({info("ad.dns", L"DNS-серверы", a.dns.empty() ? L"—" : a.dns)}, L"DNS"));
            std::vector<Row> hw = {info("ad.mac", L"MAC-адрес", a.mac)};
            if (!speedText(a.speed).empty()) hw.push_back(info("ad.speed", L"Скорость", speedText(a.speed)));
            p.groups.push_back(group(hw, L"Оборудование"));
        }
        p.buttons.push_back(footer(L"Свойства адаптера…", [c] { c.open(L"ncpa.cpl"); }));
        return p;
    }, "network");
    r.page("network/firewall", [](const Ctx& c) {
        Page p;
        p.title = L"Брандмауэр";
        p.toolbarTitleAlways = true;
        p.helpUri = L"windowsdefender://network";
        const Firewall fw = firewall();
        const wchar_t* names[3] = {L"Сеть домена", L"Частная сеть", L"Общедоступная сеть"};
        const char* keys[3] = {"domain", "private", "public"};
        std::vector<Row> rows;
        for (int i = 0; i < 3; ++i) {
            const bool on = fw.profile[i];
            const std::string key = keys[i];
            Row row = toggle(std::string("fw.") + key, names[i], [on] { return on; }, [c, key](bool v) {
                // Права администратора — только на это действие (как замок на Mac)
                if (!win::runElevated(L"firewall " + widen(key) + (v ? L" on" : L" off")))
                    c.alert(L"Не удалось изменить", L"Для этого нужны права администратора.", {{L"OK", {}, true, true}});
                c.refresh();
            });
            const NET_FW_PROFILE_TYPE2 types[3] = {NET_FW_PROFILE2_DOMAIN, NET_FW_PROFILE2_PRIVATE, NET_FW_PROFILE2_PUBLIC};
            if (fw.current & types[i]) row.desc = L"Текущая сеть";
            rows.push_back(row);
        }
        p.groups.push_back(group(rows, L"", L""));
        p.groups.push_back(group({text("fw.note", L"Брандмауэр Защитника Windows блокирует нежелательные входящие подключения к этому компьютеру.",
                                       L"Открыть «Безопасность Windows»…", [c] { c.open(L"windowsdefender://network"); })}));
        return p;
    }, "network");
    r.page("network/proxy", [](const Ctx& c) {
        Page p;
        p.title = L"Прокси-сервер";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:network-proxy";
        const wchar_t* key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";
        auto apply = [] {
            InternetSetOptionW(nullptr, INTERNET_OPTION_SETTINGS_CHANGED, nullptr, 0);
            InternetSetOptionW(nullptr, INTERNET_OPTION_REFRESH, nullptr, 0);
        };
        Row use = toggle("proxy.on", L"Использовать прокси-сервер", [key] { return win::regDword(HKEY_CURRENT_USER, key, L"ProxyEnable", 0) != 0; },
                         [key, apply](bool on) {
                             win::setRegDword(HKEY_CURRENT_USER, key, L"ProxyEnable", on ? 1 : 0);
                             apply();
                         });
        Row server = info("proxy.server", L"Адрес и порт", win::regString(HKEY_CURRENT_USER, key, L"ProxyServer", L"—"));
        Row script = info("proxy.script", L"Сценарий настройки", win::regString(HKEY_CURRENT_USER, key, L"AutoConfigURL", L"—"));
        p.groups.push_back(group({use, server, script}));
        p.groups.push_back(group({text("proxy.note", L"Адрес прокси-сервера и исключения задаются в «Параметрах Windows».", L"Изменить…",
                                       [c] { c.openWindows(L"ms-settings:network-proxy"); })}));
        return p;
    }, "network");
}

} // namespace tahoe::prefs
