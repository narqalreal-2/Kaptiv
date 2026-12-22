#include "updater.hpp"
#include "version.hpp"
#include "common.hpp"

#include <shlobj.h>
#include <shobjidl.h>
#include <knownfolders.h>
#include <winhttp.h>
#include <wrl/client.h>

#include <algorithm>
#include <cwctype>
#include <fstream>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace winshot {

namespace {

constexpr wchar_t kGitHubHost[] = L"api.github.com";
constexpr wchar_t kGitHubLatestPath[] = L"/repos/narqalreal-2/WinShot/releases/latest";

std::wstring GetCurrentExePath() {
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return std::wstring(buf, len);
}

std::wstring GetDirectoryOf(const std::wstring& fullPath) {
    const size_t pos = fullPath.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : fullPath.substr(0, pos);
}

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed);
    return wide;
}

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string utf8(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), needed, nullptr, nullptr);
    return utf8;
}

bool EqualsIgnoreCase(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    }
    return true;
}

struct WinHttpHandle {
    HINTERNET h = nullptr;
    ~WinHttpHandle() { if (h) WinHttpCloseHandle(h); }
    operator HINTERNET() const noexcept { return h; }
    explicit operator bool() const noexcept { return h != nullptr; }
};

// Basit, bağımlılıksız JSON string alanı okuyucu (escape dizilerini çözer)
bool ExtractJsonString(const std::string& json, const std::string& key, size_t startPos, std::string& outVal, size_t* outEndPos = nullptr) {
    const std::string pattern = "\"" + key + "\"";
    size_t pos = startPos;
    while ((pos = json.find(pattern, pos)) != std::string::npos) {
        pos += pattern.size();
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) ++pos;
        if (pos >= json.size() || json[pos] != ':') continue;
        ++pos;
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) ++pos;
        if (pos >= json.size() || json[pos] != '"') continue;
        ++pos;

        std::string result;
        while (pos < json.size()) {
            const char c = json[pos++];
            if (c == '"') {
                outVal = std::move(result);
                if (outEndPos) *outEndPos = pos;
                return true;
            }
            if (c == '\\' && pos < json.size()) {
                const char esc = json[pos++];
                switch (esc) {
                case '"':  result.push_back('"');  break;
                case '\\': result.push_back('\\'); break;
                case '/':  result.push_back('/');  break;
                case 'n':  result.push_back('\n'); break;
                case 'r':  result.push_back('\r'); break;
                case 't':  result.push_back('\t'); break;
                case 'u':
                    if (pos + 4 <= json.size()) {
                        unsigned int cp = 0;
                        bool ok = true;
                        for (int i = 0; i < 4; ++i) {
                            const char h = json[pos + i];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= static_cast<unsigned>(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned>(h - 'A' + 10);
                            else { ok = false; break; }
                        }
                        if (ok) {
                            pos += 4;
                            if (cp < 0x80) {
                                result.push_back(static_cast<char>(cp));
                            } else if (cp < 0x800) {
                                result.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                                result.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                            } else {
                                result.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                                result.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                                result.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                            }
                        }
                    }
                    break;
                default:
                    result.push_back(esc);
                    break;
                }
            } else {
                result.push_back(c);
            }
        }
    }
    return false;
}

// SemVer karşılaştırması: remoteTag (örn. "v1.0.3") > mevcut sürüm ise true
bool IsRemoteVersionNewer(const std::wstring& tag) {
    size_t i = 0;
    while (i < tag.size() && (tag[i] == L'v' || tag[i] == L'V' || tag[i] == L' ')) ++i;

    int parts[3] = { 0, 0, 0 };
    for (int p = 0; p < 3 && i < tag.size(); ++p) {
        int val = 0;
        bool hasDigit = false;
        while (i < tag.size() && tag[i] >= L'0' && tag[i] <= L'9') {
            val = val * 10 + (tag[i] - L'0');
            hasDigit = true;
            ++i;
        }
        if (!hasDigit) break;
        parts[p] = val;
        if (i < tag.size() && tag[i] == L'.') ++i;
        else break;
    }

    if (parts[0] != WINSHOT_VERSION_MAJOR) return parts[0] > WINSHOT_VERSION_MAJOR;
    if (parts[1] != WINSHOT_VERSION_MINOR) return parts[1] > WINSHOT_VERSION_MINOR;
    return parts[2] > WINSHOT_VERSION_PATCH;
}

std::wstring NormalizeReleaseNotes(const std::string& rawBody) {
    std::wstring w = Utf8ToWide(rawBody);
    std::wstring out;
    out.reserve(w.size() + 32);
    for (size_t i = 0; i < w.size(); ++i) {
        if (w[i] == L'\r') continue;
        if (w[i] == L'\n') {
            out += L"\r\n";
        } else {
            out.push_back(w[i]);
        }
    }
    if (out.size() > 1800) {
        out.resize(1797);
        out += L"...";
    }
    return out;
}

std::string FindExeDownloadUrl(const std::string& json) {
    size_t pos = json.find("\"assets\"");
    if (pos == std::string::npos) pos = 0;

    std::string fallbackUrl;
    std::string url;
    size_t nextPos = pos;
    while (ExtractJsonString(json, "browser_download_url", nextPos, url, &nextPos)) {
        if (fallbackUrl.empty()) fallbackUrl = url;
        std::string lower = url;
        std::transform(lower.begin(), lower.end(), lower.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower.size() >= 11 && lower.rfind("winshot.exe") == lower.size() - 11) {
            return url;
        }
        if (lower.size() >= 4 && lower.rfind(".exe") == lower.size() - 4) {
            fallbackUrl = url;
        }
    }
    return fallbackUrl;
}

} // namespace

std::wstring GetStartMenuShortcutPath() {
    PWSTR programsDir = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &programsDir)) && programsDir) {
        std::wstring result(programsDir);
        CoTaskMemFree(programsDir);
        return result + L"\\WinShot.lnk";
    }
    return {};
}

bool IsStartMenuShortcutCurrent() {
    const std::wstring lnkPath = GetStartMenuShortcutPath();
    if (lnkPath.empty() || GetFileAttributesW(lnkPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return false;
    }

    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        return false;
    }
    ComPtr<IPersistFile> pf;
    if (FAILED(link.As(&pf))) {
        return false;
    }
    if (FAILED(pf->Load(lnkPath.c_str(), STGM_READ))) {
        return false;
    }

    wchar_t target[MAX_PATH * 2]{};
    if (FAILED(link->GetPath(target, static_cast<int>(std::size(target)), nullptr, 0))) {
        return false;
    }

    return EqualsIgnoreCase(target, GetCurrentExePath());
}

HRESULT EnsureStartMenuShortcut(bool forceCreate, std::wstring& outError) {
    const std::wstring lnkPath = GetStartMenuShortcutPath();
    if (lnkPath.empty()) {
        outError = L"Başlat Menüsü klasörü bulunamadı.";
        return E_FAIL;
    }

    if (!forceCreate && IsStartMenuShortcutCurrent()) {
        return S_OK;
    }

    const std::wstring exePath = GetCurrentExePath();
    const std::wstring workDir = GetDirectoryOf(exePath);

    ComPtr<IShellLinkW> link;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
    if (FAILED(hr)) {
        outError = FormatHrError(L"IShellLink oluşturulamadı", hr);
        return hr;
    }

    link->SetPath(exePath.c_str());
    link->SetWorkingDirectory(workDir.c_str());
    link->SetDescription(L"WinShot - Windows 10 Ekran Kaydedici");
    link->SetIconLocation(exePath.c_str(), 0);

    ComPtr<IPersistFile> pf;
    hr = link.As(&pf);
    if (FAILED(hr)) {
        outError = FormatHrError(L"IPersistFile alınamadı", hr);
        return hr;
    }

    hr = pf->Save(lnkPath.c_str(), TRUE);
    if (FAILED(hr)) {
        outError = FormatHrError(L"Başlat Menüsü kısayolu kaydedilemedi", hr);
        return hr;
    }

    return S_OK;
}

UpdateCheckResult CheckForUpdatesSync() {
    UpdateCheckResult res{};

    WinHttpHandle hSession{ WinHttpOpen(
        L"WinShot/" WINSHOT_VERSION_WSTRING,
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0) };
    if (!hSession) {
        hSession.h = WinHttpOpen(
            L"WinShot/" WINSHOT_VERSION_WSTRING,
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
    }
    if (!hSession) {
        res.errorMessage = L"WinHTTP oturumu başlatılamadı.";
        return res;
    }

    WinHttpSetTimeouts(hSession, 6000, 6000, 8000, 10000);
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));

    WinHttpHandle hConnect{ WinHttpConnect(hSession, kGitHubHost, INTERNET_DEFAULT_HTTPS_PORT, 0) };
    if (!hConnect) {
        res.errorMessage = L"GitHub sunucusuna bağlanılamadı.";
        return res;
    }

    WinHttpHandle hRequest{ WinHttpOpenRequest(
        hConnect, L"GET", kGitHubLatestPath, nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) };
    if (!hRequest) {
        res.errorMessage = L"HTTP isteği oluşturulamadı.";
        return res;
    }

    const wchar_t* headers = L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n";
    if (!WinHttpSendRequest(hRequest, headers, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hRequest, nullptr))
    {
        wchar_t buf[160]{};
        swprintf_s(buf, L"GitHub API isteği başarısız (Hata=%lu).", GetLastError());
        res.errorMessage = buf;
        return res;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(
        hRequest,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,
        &statusCode,
        &statusSize,
        WINHTTP_NO_HEADER_INDEX);

    if (statusCode != 200) {
        wchar_t buf[160]{};
        swprintf_s(buf, L"GitHub yanıt kodu: HTTP %lu.", statusCode);
        res.errorMessage = buf;
        return res;
    }

    std::string body;
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
        std::vector<char> chunk(avail);
        DWORD read = 0;
        if (!WinHttpReadData(hRequest, chunk.data(), avail, &read) || read == 0) {
            break;
        }
        body.append(chunk.data(), read);
        if (body.size() > 512 * 1024) break;
    }

    std::string tagUtf8;
    if (!ExtractJsonString(body, "tag_name", 0, tagUtf8)) {
        res.errorMessage = L"GitHub sürüm bilgisi okunamadı.";
        return res;
    }

    std::string notesUtf8;
    ExtractJsonString(body, "body", 0, notesUtf8);
    const std::string dlUrlUtf8 = FindExeDownloadUrl(body);

    res.success = true;
    res.latestTag = Utf8ToWide(tagUtf8);
    res.releaseNotes = NormalizeReleaseNotes(notesUtf8);
    res.downloadUrl = Utf8ToWide(dlUrlUtf8);
    res.updateAvailable = IsRemoteVersionNewer(res.latestTag) && !res.downloadUrl.empty();
    return res;
}

UpdateInstallResult DownloadAndLaunchUpdate(
    const std::wstring& downloadUrl,
    std::function<void(uint64_t downloadedBytes, uint64_t totalBytes)> onProgress)
{
    UpdateInstallResult res{};
    if (downloadUrl.empty()) {
        res.errorMessage = L"İndirme bağlantısı bulunamadı.";
        return res;
    }

    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[256]{};
    wchar_t pathBuf[2048]{};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(hostBuf));
    uc.lpszUrlPath = pathBuf;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(pathBuf));

    if (!WinHttpCrackUrl(downloadUrl.c_str(), static_cast<DWORD>(downloadUrl.size()), 0, &uc)) {
        res.errorMessage = L"İndirme adresi çözümlenemedi.";
        return res;
    }

    WinHttpHandle hSession{ WinHttpOpen(
        L"WinShot/" WINSHOT_VERSION_WSTRING,
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0) };
    if (!hSession) {
        hSession.h = WinHttpOpen(
            L"WinShot/" WINSHOT_VERSION_WSTRING,
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
    }
    if (!hSession) {
        res.errorMessage = L"WinHTTP oturumu başlatılamadı.";
        return res;
    }

    WinHttpSetTimeouts(hSession, 8000, 8000, 15000, 30000);
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));

    WinHttpHandle hConnect{ WinHttpConnect(hSession, hostBuf, uc.nPort, 0) };
    if (!hConnect) {
        res.errorMessage = L"İndirme sunucusuna bağlanılamadı.";
        return res;
    }

    const DWORD reqFlags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle hRequest{ WinHttpOpenRequest(
        hConnect, L"GET", pathBuf, nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags) };
    if (!hRequest) {
        res.errorMessage = L"İndirme isteği oluşturulamadı.";
        return res;
    }

    if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hRequest, nullptr))
    {
        wchar_t buf[160]{};
        swprintf_s(buf, L"İndirme başlatılamadı (Hata=%lu).", GetLastError());
        res.errorMessage = buf;
        return res;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(
        hRequest,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,
        &statusCode,
        &statusSize,
        WINHTTP_NO_HEADER_INDEX);
    if (statusCode != 200) {
        wchar_t buf[160]{};
        swprintf_s(buf, L"İndirme hatası: HTTP %lu.", statusCode);
        res.errorMessage = buf;
        return res;
    }

    wchar_t lenBuf[64]{};
    DWORD lenBufSize = sizeof(lenBuf);
    uint64_t totalBytes = 0;
    if (WinHttpQueryHeaders(
            hRequest, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
            lenBuf, &lenBufSize, WINHTTP_NO_HEADER_INDEX))
    {
        totalBytes = _wcstoui64(lenBuf, nullptr, 10);
    }

    const std::wstring exePath = GetCurrentExePath();
    const std::wstring exeDir = GetDirectoryOf(exePath);
    const std::wstring newExePath = exeDir + L"\\winshot_new.exe";

    HANDLE hFile = CreateFileW(
        newExePath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        res.errorMessage = L"winshot_new.exe oluşturulamadı (klasör yazma iznini kontrol edin).";
        return res;
    }

    uint64_t downloaded = 0;
    bool checkedMagic = false;
    bool validPe = false;
    std::vector<char> buffer(32768);

    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
        DWORD toRead = std::min<DWORD>(avail, static_cast<DWORD>(buffer.size()));
        DWORD read = 0;
        if (!WinHttpReadData(hRequest, buffer.data(), toRead, &read) || read == 0) {
            break;
        }
        if (!checkedMagic && read >= 2) {
            checkedMagic = true;
            validPe = (buffer[0] == 'M' && buffer[1] == 'Z');
        }
        DWORD written = 0;
        if (!WriteFile(hFile, buffer.data(), read, &written, nullptr) || written != read) {
            CloseHandle(hFile);
            DeleteFileW(newExePath.c_str());
            res.errorMessage = L"Güncelleme dosyası diske yazılamadı.";
            return res;
        }
        downloaded += read;
        if (onProgress) {
            onProgress(downloaded, totalBytes);
        }
    }
    CloseHandle(hFile);

    if (!validPe || downloaded < 64 * 1024) {
        DeleteFileW(newExePath.c_str());
        res.errorMessage = L"İndirilen dosya geçerli bir WinShot yürütülebilir dosyası değil.";
        return res;
    }

    // Mevcut süreç kapandıktan sonra winshot.exe'yi değiştirip yeniden başlatan yardımcı .cmd betiği
    wchar_t tempDir[MAX_PATH]{};
    GetTempPathW(static_cast<DWORD>(std::size(tempDir)), tempDir);
    const std::wstring batPath = std::wstring(tempDir) + L"winshot_update.cmd";

    const DWORD pid = GetCurrentProcessId();
    std::string script;
    script += "@echo off\r\n";
    script += "chcp 65001 >nul\r\n";
    script += "setlocal\r\n";
    script += "set \"PID=" + std::to_string(pid) + "\"\r\n";
    script += "set \"TARGET=" + WideToUtf8(exePath) + "\"\r\n";
    script += "set \"NEWFILE=" + WideToUtf8(newExePath) + "\"\r\n";
    script += ":waitloop\r\n";
    script += "tasklist /FI \"PID eq %PID%\" 2>nul | find \"%PID%\" >nul\r\n";
    script += "if not errorlevel 1 (\r\n";
    script += "  timeout /t 1 /nobreak >nul\r\n";
    script += "  goto waitloop\r\n";
    script += ")\r\n";
    script += "move /Y \"%NEWFILE%\" \"%TARGET%\" >nul\r\n";
    script += "if errorlevel 1 (\r\n";
    script += "  copy /Y \"%NEWFILE%\" \"%TARGET%\" >nul\r\n";
    script += "  del /F /Q \"%NEWFILE%\" >nul\r\n";
    script += ")\r\n";
    script += "start \"\" \"%TARGET%\"\r\n";
    script += "del /F /Q \"%~f0\" >nul\r\n";

    {
        HANDLE hBat = CreateFileW(
            batPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hBat == INVALID_HANDLE_VALUE) {
            DeleteFileW(newExePath.c_str());
            res.errorMessage = L"Güncelleme yardımcı betiği oluşturulamadı.";
            return res;
        }
        DWORD written = 0;
        WriteFile(hBat, script.data(), static_cast<DWORD>(script.size()), &written, nullptr);
        CloseHandle(hBat);
    }

    std::wstring cmdLine = L"cmd.exe /C \"" + batPath + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    if (!CreateProcessW(
            nullptr, cmdLine.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW, nullptr, exeDir.c_str(), &si, &pi))
    {
        DeleteFileW(batPath.c_str());
        DeleteFileW(newExePath.c_str());
        res.errorMessage = L"Güncelleme işlemi başlatılamadı.";
        return res;
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    res.success = true;
    return res;
}

} // namespace winshot
