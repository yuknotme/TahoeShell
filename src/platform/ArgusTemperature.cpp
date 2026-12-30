#include "platform/ArgusTemperature.h"
#include "core/Json.h"
#include <shlobj.h>
#include <cmath>

namespace tahoe {
namespace {
// Документация v0.10.1: docs-en/guide/settings/ai-access.md, automation/{mcp,answers}.rs.
// В фоне интервал Argus может вырасти до 30 с. Возраст у ответа свой, а не с начала работы TahoeShell.
constexpr double kMaxAgeSeconds = 35.0;
constexpr size_t kLimit = 256 * 1024;
constexpr char kProtocol[] = "2025-06-18";

struct Handle {
    HANDLE h = nullptr;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    void reset() {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
        h = nullptr;
    }
    ~Handle() { reset(); }
};

std::wstring executable() {
#ifdef TAHOE_QA_ARGUS
    // Фикстура запускает только второй экземпляр своего тестового exe.
    wchar_t self[2048]{};
    DWORD n = GetModuleFileNameW(nullptr, self, (DWORD)std::size(self));
    return n && n < std::size(self) ? std::wstring(self, n) : std::wstring{};
#else
    // Известный каталог установщика. Не ищем в PATH, текущем каталоге, реестре пользователя или конфиге.
    PWSTR folder = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, KF_FLAG_DEFAULT, nullptr, &folder))) return {};
    std::wstring path = std::wstring(folder) + L"\\Argus\\argus.exe";
    CoTaskMemFree(folder);
    DWORD dummy = 0, size = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!size || size > 2 * 1024 * 1024) return {};
    std::vector<BYTE> bytes(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, bytes.data())) return {};
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(bytes.data(), L"\\", reinterpret_cast<void**>(&info), &length) || length < sizeof(*info) ||
        !info || info->dwSignature != VS_FFI_SIGNATURE) return {};
    // До 0.10.1 флаг --mcp может быть неизвестен. Обычное окно вместо клиента не открываем.
    if (info->dwFileVersionMS < MAKELONG(10, 0) ||
        (info->dwFileVersionMS == MAKELONG(10, 0) && HIWORD(info->dwFileVersionLS) < 1)) return {};
    return path;
#endif
}

ArgusReading decode(const Json& result, ULONGLONG started) {
    if (!result.isObject() || result["isError"].boolean(true)) return {ArgusState::Unavailable};
    const auto& content = result["content"];
    if (!content.isArray() || content.size() != 1 || content[0]["type"].str() != "text" || !content[0]["text"].isString())
        return {ArgusState::Unavailable};
    // Другие поля не сохраняем, в журнал и по сети не отправляем.
    const auto overview = Json::parse(content[0]["text"].str());
    if (!overview.isObject() || !overview["cpu"].isObject()) return {ArgusState::Unavailable};
    const Json& age = overview["sampleAgeSeconds"];
    if (!age.isNumber() || !std::isfinite(age.num()) || age.num() < 0 || age.num() >= kMaxAgeSeconds) return {ArgusState::Stale};
    const Json& value = overview["cpu"]["packageCelsius"];
    if (!value.isNumber() || !std::isfinite(value.num()) || !(value.num() > 0 && value.num() < 150)) return {ArgusState::NoSensor};
    const auto until = started + (ULONGLONG)((kMaxAgeSeconds - age.num()) * 1000.0);
    if (GetTickCount64() >= until) return {ArgusState::Stale};
    return {ArgusState::Ok, (float)value.num(), until};
}
} // namespace

struct ArgusTemperature::Session {
    Handle child, job, input, output;
    int sequence = 1;
    std::string buffer;
    ~Session() {
        // EOF — обычное завершение MCP. Только наш stdio-потомок в собственном job, не работающий диспетчер Argus.
        input.reset();
        if (child.h) WaitForSingleObject(child.h, 65);
        job.reset();
    }

    bool start(const std::wstring& path) {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        Handle inRead, outWrite, errors;
        if (!CreatePipe(&inRead.h, &input.h, &sa, 4096) || !CreatePipe(&output.h, &outWrite.h, &sa, 65536) ||
            !SetHandleInformation(input.h, HANDLE_FLAG_INHERIT, 0) || !SetHandleInformation(output.h, HANDLE_FLAG_INHERIT, 0)) return false;
        errors.h = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (errors.h == INVALID_HANDLE_VALUE) return false;

        job.h = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job.h || !SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) return false;
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.StartupInfo.wShowWindow = SW_HIDE;
        si.StartupInfo.hStdInput = inRead.h;
        si.StartupInfo.hStdOutput = outWrite.h;
        si.StartupInfo.hStdError = errors.h;
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
        if (!size) return false;
        std::vector<BYTE> attributes(size);
        si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
        if (!InitializeProcThreadAttributeList(si.lpAttributeList, 2, 0, &size)) return false;
        HANDLE inherit[] = {inRead.h, outWrite.h, errors.h};
        PROCESS_INFORMATION pi{};
        std::wstring command = L"\"" + path + L"\" --mcp";
        const std::wstring dir = path.substr(0, path.find_last_of(L'\\'));
        const bool launched =
            UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof(inherit), nullptr, nullptr) &&
            UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job.h, sizeof(HANDLE), nullptr, nullptr) &&
            CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                           nullptr, dir.c_str(), &si.StartupInfo, &pi);
        DeleteProcThreadAttributeList(si.lpAttributeList);
        if (!launched) return false;
        CloseHandle(pi.hThread);
        child.h = pi.hProcess;
        return true;
    }

    bool send(std::string text) {
        // Только короткие фиксированные команды. До ответа не посылаем следующего запроса.
        text += '\n';
        DWORD written = 0;
        return text.size() < 1024 && WriteFile(input.h, text.data(), (DWORD)text.size(), &written, nullptr) && written == text.size();
    }
    bool receive(int id, Json& result, ULONGLONG deadline, const std::function<bool()>& cancelled) {
        size_t total = 0;
        while (!cancelled() && GetTickCount64() < deadline) {
            const size_t end = buffer.find('\n');
            if (end != std::string::npos) {
                Json envelope = Json::parse(buffer.substr(0, end));
                buffer.erase(0, end + 1);
                if (envelope["jsonrpc"].str() != "2.0") return false;
                if (envelope["id"].isNull() && envelope["method"].isString()) continue; // уведомление
                if (!envelope["id"].isNumber() || envelope["id"].num() != id || !envelope["error"].isNull() ||
                    !envelope["result"].isObject()) return false;
                result = envelope["result"];
                return true;
            }
            DWORD available = 0;
            if (!PeekNamedPipe(output.h, nullptr, 0, nullptr, &available, nullptr)) return false;
            if (!available) {
                if (WaitForSingleObject(child.h, 8) != WAIT_TIMEOUT) return false;
                continue;
            }
            char block[8192];
            DWORD got = 0;
            if (!ReadFile(output.h, block, std::min<DWORD>(available, sizeof(block)), &got, nullptr) || !got) return false;
            total += got;
            if (total > kLimit) return false;
            buffer.append(block, got);
        }
        return false;
    }
    bool negotiate(const std::function<bool()>& cancelled) {
        Json init;
        return send(std::string(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":")") + kProtocol +
                    R"(","capabilities":{},"clientInfo":{"name":"TahoeShell","version":"1"}}})") &&
               receive(1, init, GetTickCount64() + 1600, cancelled) &&
               init["protocolVersion"].str() == kProtocol && init["serverInfo"]["name"].str() == "argus" &&
               init["capabilities"]["tools"].isObject() && !cancelled() &&
               send(R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    }
    ArgusReading sample(const std::function<bool()>& cancelled) {
        Json result;
        const ULONGLONG started = GetTickCount64();
        const int id = ++sequence;
        if (cancelled() || !send(std::string(R"({"jsonrpc":"2.0","id":)") + std::to_string(id) +
                                 R"(,"method":"tools/call","params":{"name":"get_overview","arguments":{}}})") ||
            !receive(id, result, started + 950, cancelled)) return {ArgusState::Unavailable};
        return decode(result, started);
    }
};

ArgusTemperature::ArgusTemperature() = default;
ArgusTemperature::~ArgusTemperature() = default;

void ArgusTemperature::disconnect() {
    session_.reset();
    retryAt_ = 0;
}

ArgusReading ArgusTemperature::read(const std::function<bool()>& cancelled) {
    if (cancelled()) { disconnect(); return {}; }
    if (GetTickCount64() < retryAt_) return {failure_};
    auto fail = [&](ArgusState why) -> ArgusReading {
        disconnect();
        if (cancelled()) return {};
        failure_ = why;
        retryAt_ = GetTickCount64() + (why == ArgusState::Missing ? 60000 : 15000);
        return {why};
    };
    if (!session_) {
        const auto path = executable();
        if (path.empty()) return fail(ArgusState::Missing);
        session_ = std::make_unique<Session>();
        if (cancelled() || !session_->start(path) || !session_->negotiate(cancelled)) return fail(ArgusState::Unavailable);
    }
    auto reading = session_->sample(cancelled);
    if (reading.state == ArgusState::Unavailable || cancelled()) return fail(ArgusState::Unavailable);
    return reading;
}
} // namespace tahoe
