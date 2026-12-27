#include "synth_backend.h"

#include "platform.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(ECW_DIRECT_NATIVE)
#include "ecw_synth.h"
#else
// The compiled CTAUD9X reconstruction backs ECW_COMPILED_DIRECT builds and the
// in-process default engine of worker (64-bit x86) builds.
#include "vxd_compiled.h"
#endif

#if !defined(ECW_DIRECT_NATIVE) && !defined(ECW_COMPILED_DIRECT)
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#endif

namespace ecwcli {
namespace {

std::string kindName(DriverKind kind)
{
    return kind == DriverKind::vxd ? "vxd" : "wdm";
}

std::string modeName(EngineMode mode)
{
    switch (mode) {
    case EngineMode::native:
        return "native";
    case EngineMode::decompiled:
        return "decompiled";
    default:
        return "auto";
    }
}

#if defined(ECW_DIRECT_NATIVE)

class DirectSynth final : public SynthBackend {
public:
    DirectSynth(DriverKind kind, EngineMode mode,
                const std::filesystem::path& driverPath,
                const std::filesystem::path& ecwPath)
        : synth_(std::make_unique<ecw::Synth>(
              kind == DriverKind::vxd ? ecw::DriverKind::vxd
                                      : ecw::DriverKind::wdm,
              driverPath, ecwPath,
              mode == EngineMode::native
                  ? ecw::EngineMode::native
                  : (mode == EngineMode::decompiled
                         ? ecw::EngineMode::decompiled
                         : ecw::EngineMode::automatic)))
    {
    }

    void sendMidi(std::uint32_t dword) override { synth_->sendMidi(dword); }

    void renderBlock(std::int16_t* outFrames) override
    {
        synth_->renderBlock(outFrames);
    }

    void setEffectsFlags(std::uint32_t flags) override
    {
        synth_->setEffectsFlags(flags);
    }

    std::uint32_t effectsFlags() override
    {
        return synth_->effectsFlags();
    }

    std::string engineDescription() const override
    {
        return "native direct";
    }

    void close() override
    {
        synth_.reset();
    }

private:
    std::unique_ptr<ecw::Synth> synth_;
};

#else

class CompiledDirectSynth final : public SynthBackend {
public:
    CompiledDirectSynth(DriverKind kind, EngineMode mode,
                        const std::filesystem::path&,
                        const std::filesystem::path& ecwPath)
        : synth_(ecwPath)
    {
        if (kind != DriverKind::vxd || mode == EngineMode::native) {
            throw std::runtime_error(
                "this build only supports the compiled CTAUD9X engine; "
                "original CTAUD9X.VXD/CTAUD2K.SYS driver files are unavailable "
                "on this architecture");
        }
    }

    void sendMidi(std::uint32_t dword) override { synth_.sendMidi(dword); }

    void renderBlock(std::int16_t* outFrames) override
    {
        synth_.renderBlock(outFrames);
    }

    void setEffectsFlags(std::uint32_t flags) override
    {
        synth_.setEffectsFlags(flags);
    }

    std::uint32_t effectsFlags() override
    {
        return synth_.effectsFlags();
    }

    std::string engineDescription() const override
    {
        return "native compiled";
    }

    void close() override
    {
    }

private:
    ecw::CompiledVxdSynth synth_;
};

#if !defined(ECW_COMPILED_DIRECT)

class WorkerProcess {
public:
    WorkerProcess(DriverKind kind, EngineMode mode,
                  const std::filesystem::path& driverPath,
                  const std::filesystem::path& ecwPath,
                  const std::filesystem::path& workerPath = {})
    {
        const auto worker = !workerPath.empty()
            ? std::optional<std::filesystem::path>(workerPath)
            : findNativeWorker();
        if (!worker) {
            throw std::runtime_error(
                "32-bit native engine worker (ecwsynth-worker.exe) not found; "
                "it is required only for the original driver images (--driver "
                "wdm, or --driver vxd with an explicit --vxd PATH); build it "
                "from native/ or point ECWSYNTH_NATIVE_WORKER at an existing "
                "ecwsynth-worker.exe");
        }
        const std::string kindText = kindName(kind);
        const std::string modeText = modeName(mode);
        const std::string driverText = pathToString(std::filesystem::absolute(driverPath));
        const std::string ecwText = pathToString(std::filesystem::absolute(ecwPath));

#if defined(_WIN32)
        launchWindows(*worker, kindText, driverText, ecwText, modeText);
#else
        const auto wine = findExecutableInPath("wine");
        const auto wine64 = wine ? std::nullopt : findExecutableInPath("wine64");
        if (!wine && !wine64) {
            throw std::runtime_error(
                "Wine (wine or wine64) not found; the 32-bit worker that runs "
                "the original driver images (--driver wdm, or --driver vxd with "
                "an explicit --vxd PATH) needs Wine on this platform");
        }
        std::vector<std::string> argv;
        argv.push_back(wine ? *wine : *wine64);
        argv.push_back(pathToString(*worker));
        argv.push_back(kindText);
        argv.push_back(winePath(driverPath));
        argv.push_back(winePath(ecwPath));
        argv.push_back(modeText);
        launchPosix(argv);
#endif
        const std::uint8_t status = readByte();
        if (status != 0) {
            const std::uint32_t length = readU32();
            std::string message = readString(length);
            const std::string err = readStderrUntilExit();
            if (!err.empty()) {
                message += " (worker stderr: " + err + ")";
            }
            cleanup();
            throw std::runtime_error("native synth init failed: " + message);
        }
    }

    ~WorkerProcess()
    {
        try {
            close();
        } catch (...) {
        }
    }

    WorkerProcess(const WorkerProcess&) = delete;
    WorkerProcess& operator=(const WorkerProcess&) = delete;

    void sendMidi(std::uint32_t dword)
    {
        std::uint8_t command = 1;
        writeAll(&command, 1);
        writeU32(dword);
        readStatus();
    }

    void renderBlock(std::int16_t* outFrames)
    {
        std::uint8_t command = 2;
        writeAll(&command, 1);
        readStatus();
        readExact(outFrames, 1024);
    }

    void setEffectsFlags(std::uint32_t flags)
    {
        std::uint8_t command = 3;
        writeAll(&command, 1);
        writeU32(flags);
        readStatus();
    }

    std::uint32_t effectsFlags()
    {
        std::uint8_t command = 4;
        writeAll(&command, 1);
        readStatus();
        return readU32();
    }

    void close()
    {
        if (!open_)
            return;
        try {
            std::uint8_t command = 5;
            writeAll(&command, 1);
            readStatus();
        } catch (...) {
        }
        cleanup();
    }

private:
    void readStatus()
    {
        const std::uint8_t status = readByte();
        if (status != 0) {
            const std::uint32_t length = readU32();
            const std::string message = readString(length);
            throw std::runtime_error("native synth error: " + message);
        }
    }

    std::uint8_t readByte()
    {
        std::uint8_t value = 0;
        readExact(&value, 1);
        return value;
    }

    std::uint32_t readU32()
    {
        std::uint8_t bytes[4] {};
        readExact(bytes, 4);
        return static_cast<std::uint32_t>(bytes[0])
            | (static_cast<std::uint32_t>(bytes[1]) << 8)
            | (static_cast<std::uint32_t>(bytes[2]) << 16)
            | (static_cast<std::uint32_t>(bytes[3]) << 24);
    }

    std::string readString(std::uint32_t length)
    {
        std::string out(length, '\0');
        if (length > 0)
            readExact(out.data(), length);
        return out;
    }

#if defined(_WIN32)
    static void closeHandle(HANDLE& handle)
    {
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
        handle = nullptr;
    }

    static std::wstring quoteArg(const std::wstring& arg)
    {
        if (arg.empty())
            return L"\"\"";
        if (arg.find_first_of(L" \t\n\v\"") == std::wstring::npos)
            return arg;
        std::wstring out = L"\"";
        std::size_t backslashes = 0;
        for (wchar_t ch : arg) {
            if (ch == L'\\') {
                ++backslashes;
            } else if (ch == L'"') {
                out.append(backslashes * 2 + 1, L'\\');
                out.push_back(L'"');
                backslashes = 0;
            } else {
                out.append(backslashes, L'\\');
                backslashes = 0;
                out.push_back(ch);
            }
        }
        out.append(backslashes * 2, L'\\');
        out.push_back(L'"');
        return out;
    }

    void launchWindows(const std::filesystem::path& worker,
                       const std::string& kind, const std::string& driver,
                       const std::string& ecw, const std::string& mode)
    {
        SECURITY_ATTRIBUTES security { sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
        HANDLE childInRead = nullptr;
        HANDLE parentInWrite = nullptr;
        HANDLE childOutWrite = nullptr;
        HANDLE parentOutRead = nullptr;
        HANDLE childErrWrite = nullptr;
        HANDLE parentErrRead = nullptr;
        auto closeLocal = [&]() {
            closeHandle(childInRead);
            closeHandle(parentInWrite);
            closeHandle(childOutWrite);
            closeHandle(parentOutRead);
            closeHandle(childErrWrite);
            closeHandle(parentErrRead);
        };
        if (!CreatePipe(&childInRead, &parentInWrite, &security, 0)
            || !CreatePipe(&parentOutRead, &childOutWrite, &security, 0)
            || !CreatePipe(&parentErrRead, &childErrWrite, &security, 0)) {
            closeLocal();
            throw std::runtime_error("cannot create native worker pipes");
        }
        SetHandleInformation(parentInWrite, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(parentOutRead, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(parentErrRead, HANDLE_FLAG_INHERIT, 0);

        const std::wstring workerText = worker.wstring();
        const std::wstring kindWide(kind.begin(), kind.end());
        const std::wstring modeWide(mode.begin(), mode.end());
        std::wstring commandLine = quoteArg(workerText + L"") + L" "
            + quoteArg(kindWide) + L" "
            + quoteArg(std::filesystem::path(driver).wstring()) + L" "
            + quoteArg(std::filesystem::path(ecw).wstring()) + L" "
            + quoteArg(modeWide);

        STARTUPINFOW startup {};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = childInRead;
        startup.hStdOutput = childOutWrite;
        startup.hStdError = childErrWrite;
        PROCESS_INFORMATION process {};
        const BOOL ok = CreateProcessW(
            workerText.c_str(), commandLine.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
        closeHandle(childInRead);
        closeHandle(childOutWrite);
        closeHandle(childErrWrite);
        if (!ok) {
            closeHandle(parentInWrite);
            closeHandle(parentOutRead);
            closeHandle(parentErrRead);
            throw std::runtime_error("cannot launch native worker executable");
        }
        CloseHandle(process.hThread);
        process_ = process.hProcess;
        write_ = parentInWrite;
        read_ = parentOutRead;
        errRead_ = parentErrRead;
        open_ = true;
    }

    void cleanup()
    {
        closeHandle(write_);
        closeHandle(read_);
        closeHandle(errRead_);
        if (process_ != nullptr) {
            WaitForSingleObject(process_, 2000);
            CloseHandle(process_);
            process_ = nullptr;
        }
        open_ = false;
    }
#else
    void launchPosix(const std::vector<std::string>& argv)
    {
        int inPipe[2] {-1, -1};
        int outPipe[2] {-1, -1};
        int errPipe[2] {-1, -1};
        if (::pipe(inPipe) != 0 || ::pipe(outPipe) != 0 || ::pipe(errPipe) != 0) {
            if (inPipe[0] >= 0) { ::close(inPipe[0]); ::close(inPipe[1]); }
            if (outPipe[0] >= 0) { ::close(outPipe[0]); ::close(outPipe[1]); }
            if (errPipe[0] >= 0) { ::close(errPipe[0]); ::close(errPipe[1]); }
            throw std::runtime_error("cannot create native worker pipes");
        }
        const pid_t pid = ::fork();
        if (pid < 0) {
            ::close(inPipe[0]); ::close(inPipe[1]);
            ::close(outPipe[0]); ::close(outPipe[1]);
            ::close(errPipe[0]); ::close(errPipe[1]);
            throw std::runtime_error("cannot fork native worker process");
        }
        if (pid == 0) {
            ::dup2(inPipe[0], STDIN_FILENO);
            ::dup2(outPipe[1], STDOUT_FILENO);
            ::dup2(errPipe[1], STDERR_FILENO);
            ::close(inPipe[0]); ::close(inPipe[1]);
            ::close(outPipe[0]); ::close(outPipe[1]);
            ::close(errPipe[0]); ::close(errPipe[1]);
            std::vector<char*> args;
            args.reserve(argv.size() + 1);
            for (const auto& arg : argv)
                args.push_back(const_cast<char*>(arg.c_str()));
            args.push_back(nullptr);
            ::execvp(args[0], args.data());
            _exit(127);
        }
        ::close(inPipe[0]);
        ::close(outPipe[1]);
        ::close(errPipe[1]);
        writeFd_ = inPipe[1];
        readFd_ = outPipe[0];
        errFd_ = errPipe[0];
        processId_ = pid;
        open_ = true;
    }

    void cleanup()
    {
        if (writeFd_ >= 0) { ::close(writeFd_); writeFd_ = -1; }
        if (readFd_ >= 0) { ::close(readFd_); readFd_ = -1; }
        if (errFd_ >= 0) { ::close(errFd_); errFd_ = -1; }
        if (processId_ > 0) {
            int status = 0;
            ::waitpid(processId_, &status, 0);
            processId_ = -1;
        }
        open_ = false;
    }
#endif

    void readExact(void* data, std::size_t size)
    {
        auto* cursor = static_cast<std::uint8_t*>(data);
        while (size > 0) {
#if defined(_WIN32)
            DWORD got = 0;
            if (!ReadFile(read_, cursor, static_cast<DWORD>(size), &got, nullptr)
                || got == 0) {
                throw std::runtime_error("native worker closed stdout");
            }
#else
            const ssize_t got = ::read(readFd_, cursor, size);
            if (got < 0 && errno == EINTR)
                continue;
            if (got <= 0)
                throw std::runtime_error("native worker closed stdout");
#endif
            cursor += got;
            size -= static_cast<std::size_t>(got);
        }
    }

    void writeAll(const void* data, std::size_t size)
    {
        const auto* cursor = static_cast<const std::uint8_t*>(data);
        while (size > 0) {
#if defined(_WIN32)
            DWORD wrote = 0;
            if (!WriteFile(write_, cursor, static_cast<DWORD>(size), &wrote, nullptr)
                || wrote == 0) {
                throw std::runtime_error("native worker closed stdin");
            }
#else
            const ssize_t wrote = ::write(writeFd_, cursor, size);
            if (wrote < 0 && errno == EINTR)
                continue;
            if (wrote <= 0)
                throw std::runtime_error("native worker closed stdin");
#endif
            cursor += wrote;
            size -= static_cast<std::size_t>(wrote);
        }
    }

    void writeU32(std::uint32_t value)
    {
        const std::uint8_t bytes[4] {
            static_cast<std::uint8_t>(value),
            static_cast<std::uint8_t>(value >> 8),
            static_cast<std::uint8_t>(value >> 16),
            static_cast<std::uint8_t>(value >> 24),
        };
        writeAll(bytes, sizeof(bytes));
    }

    std::string readStderrUntilExit()
    {
#if defined(_WIN32)
        std::string out;
        if (errRead_ == nullptr)
            return out;
        char buffer[512];
        for (;;) {
            DWORD got = 0;
            if (!ReadFile(errRead_, buffer, sizeof(buffer), &got, nullptr)
                || got == 0)
                break;
            out.append(buffer, got);
            if (out.size() >= 8192)
                break;
        }
        return out;
#else
        std::string out;
        if (errFd_ < 0)
            return out;
        char buffer[512];
        for (;;) {
            const ssize_t got = ::read(errFd_, buffer, sizeof(buffer));
            if (got < 0 && errno == EINTR)
                continue;
            if (got <= 0)
                break;
            out.append(buffer, static_cast<std::size_t>(got));
            if (out.size() >= 8192)
                break;
        }
        while (!out.empty()
               && (out.back() == '\n' || out.back() == '\r' || out.back() == ' '))
            out.pop_back();
        return out;
#endif
    }

    bool open_ = false;
#if defined(_WIN32)
    HANDLE process_ = nullptr;
    HANDLE write_ = nullptr;
    HANDLE read_ = nullptr;
    HANDLE errRead_ = nullptr;
#else
    pid_t processId_ = -1;
    int writeFd_ = -1;
    int readFd_ = -1;
    int errFd_ = -1;
#endif
};

class WorkerSynth final : public SynthBackend {
public:
    WorkerSynth(DriverKind kind, EngineMode mode,
                const std::filesystem::path& driverPath,
                const std::filesystem::path& ecwPath,
                const std::filesystem::path& workerPath = {})
        : process_(std::make_unique<WorkerProcess>(
              kind, mode, driverPath, ecwPath, workerPath))
    {
    }

    void sendMidi(std::uint32_t dword) override
    {
        process_->sendMidi(dword);
    }

    void renderBlock(std::int16_t* outFrames) override
    {
        process_->renderBlock(outFrames);
    }

    void setEffectsFlags(std::uint32_t flags) override
    {
        process_->setEffectsFlags(flags);
    }

    std::uint32_t effectsFlags() override
    {
        return process_->effectsFlags();
    }

    std::string engineDescription() const override
    {
        return "native worker";
    }

    void close() override
    {
        process_->close();
    }

private:
    std::unique_ptr<WorkerProcess> process_;
};

#endif // !ECW_COMPILED_DIRECT

#endif // ECW_DIRECT_NATIVE

} // namespace

std::unique_ptr<SynthBackend> createSynthBackend(
    DriverKind kind, EngineMode mode, const std::filesystem::path& driverPath,
    const std::filesystem::path& ecwPath,
    const std::filesystem::path& workerPath)
{
#if defined(ECW_DIRECT_NATIVE)
    (void)workerPath;
    return std::make_unique<DirectSynth>(kind, mode, driverPath, ecwPath);
#elif defined(ECW_COMPILED_DIRECT)
    (void)driverPath;
    (void)workerPath;
    return std::make_unique<CompiledDirectSynth>(kind, mode, driverPath, ecwPath);
#else
    // Worker (64-bit x86) builds link the compiled CTAUD9X core in-process,
    // so the default decompiled engine needs neither the 32-bit worker nor
    // Wine. The worker is used only when an original driver image was
    // explicitly requested (mapped VxD or WDM).
    if (kind == DriverKind::vxd && mode == EngineMode::decompiled) {
        return std::make_unique<CompiledDirectSynth>(kind, mode, driverPath, ecwPath);
    }
    return std::make_unique<WorkerSynth>(
        kind, mode, driverPath, ecwPath, workerPath);
#endif
}

const char* plannedEngineLabel(DriverKind kind, EngineMode mode)
{
#if defined(ECW_DIRECT_NATIVE)
    (void)kind;
    (void)mode;
    return "native direct";
#elif defined(ECW_COMPILED_DIRECT)
    (void)kind;
    (void)mode;
    return "native compiled";
#else
    if (kind == DriverKind::vxd && mode == EngineMode::decompiled) {
        return "native compiled";
    }
    return "native worker";
#endif
}

} // namespace ecwcli
