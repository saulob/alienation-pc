// Update network tests: the controller against a scripted loopback HTTP server. Every failure must end in a
// terminal state that offers a retry, and a retry must start clean.
// Run: aln-update-network-tests

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <trg/download.h>

#include "net/online_version.h"
#include "run_header.h"
#include "test_temp_dir.h"
#include "updater/sha256.h"
#include "updater/third_party/miniz/miniz.h"
#include "updater/update_controller.h"
#include "updater/update_paths.h"
#include "updater/update_platform.h"
#include "update_config.h"

using namespace trg::update;

#ifndef _WIN32
namespace {

enum class PollFault { kNone, kFail, kInterrupt };
std::atomic<PollFault> g_poll_fault{PollFault::kNone};
std::atomic<int> g_poll_interrupts{0};
std::filesystem::path g_poll_fail_after;

}  // namespace

// Replaces the C library's poll in this test program, so the curl transport can be given poll() errors.
extern "C" int poll(pollfd* fds, nfds_t count, int timeout) {
  using Poll = int (*)(pollfd*, nfds_t, int);
  static const Poll real = reinterpret_cast<Poll>(dlsym(RTLD_NEXT, "poll"));
  const PollFault fault = g_poll_fault.load();
  if (fault == PollFault::kFail && std::filesystem::exists(g_poll_fail_after)) {
    errno = ENOMEM;
    return -1;
  }
  if (fault == PollFault::kInterrupt && g_poll_interrupts.fetch_sub(1) > 0) {
    errno = EINTR;
    return -1;
  }
  return real(fds, count, timeout);
}
#endif

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNoSocket = INVALID_SOCKET;
constexpr int kNoSignal = 0;
void CloseSocket(Socket s) { closesocket(s); }
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
constexpr int kNoSignal = MSG_NOSIGNAL;
void CloseSocket(Socket s) { close(s); }
#endif

bool Readable(Socket socket, int milliseconds) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(socket, &set);
  timeval timeout{milliseconds / 1000, (milliseconds % 1000) * 1000};
  return select(int(socket) + 1, &set, nullptr, nullptr, &timeout) > 0;
}

struct Step {
  enum class Kind { kBody, kStatus, kRedirect, kCutShort, kStall, kNoLength, kChunked, kChunkedCut, kDrip, kSilent };
  Kind kind = Kind::kBody;
  int status = 200;
  std::string body;
  std::string location;
};

Step Body(std::string body) { return {Step::Kind::kBody, 200, std::move(body), {}}; }
Step Status(int status) { return {Step::Kind::kStatus, status, "unavailable", {}}; }
Step Redirect(std::string location) { return {Step::Kind::kRedirect, 302, {}, std::move(location)}; }
Step CutShort(std::string body) { return {Step::Kind::kCutShort, 200, std::move(body), {}}; }
Step Stall(std::string body) { return {Step::Kind::kStall, 200, std::move(body), {}}; }
Step RedirectWithBody(std::string location, std::string body) {
  return {Step::Kind::kRedirect, 302, std::move(body), std::move(location)};
}
Step NoLength(std::string body) { return {Step::Kind::kNoLength, 200, std::move(body), {}}; }
Step Chunked(std::string body) { return {Step::Kind::kChunked, 200, std::move(body), {}}; }
Step ChunkedCut(std::string body) { return {Step::Kind::kChunkedCut, 200, std::move(body), {}}; }
// One byte every 100 ms, each well inside the receive timeout.
Step Drip(std::string body) { return {Step::Kind::kDrip, 200, std::move(body), {}}; }
// Reads the request and never answers.
Step Silent() { return {Step::Kind::kSilent, 200, {}, {}}; }

// Serves one connection at a time. A path's steps answer its requests in order; the last one repeats.
class Server {
 public:
  Server() {
#ifdef _WIN32
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    listener_ = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    listen(listener_, 8);
    socklen_t length = sizeof(address);
    getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length);
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] { Run(); });
  }
  ~Server() {
    stop_ = true;
    thread_.join();
    CloseSocket(listener_);
#ifdef _WIN32
    WSACleanup();
#endif
  }

  std::string Url(const std::string& path) const { return "http://127.0.0.1:" + std::to_string(port_) + path; }
  bool Allows(const std::string& url) const { return url.rfind(Url("/"), 0) == 0; }

  void Script(const std::string& path, std::vector<Step> steps) {
    std::lock_guard<std::mutex> lock(mutex_);
    scripts_[path] = std::move(steps);
    counts_[path] = 0;
  }
  int Requests(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    return counts_[path];
  }
  std::string LastRequest(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    return requests_[path];
  }

 private:
  void Run() {
    while (!stop_) {
      if (!Readable(listener_, 50)) {
        continue;
      }
      const Socket client = accept(listener_, nullptr, nullptr);
      if (client != kNoSocket) {
        Serve(client);
        CloseSocket(client);
      }
    }
  }

  void Send(Socket client, const std::string& text) { send(client, text.data(), int(text.size()), kNoSignal); }

  void Serve(Socket client) {
    std::string request;
    char buffer[2048];
    while (request.find("\r\n\r\n") == std::string::npos && Readable(client, 2000)) {
      const int count = recv(client, buffer, sizeof(buffer), 0);
      if (count <= 0) {
        return;
      }
      request.append(buffer, size_t(count));
    }
    const size_t start = request.find(' ');
    const size_t end = request.find(' ', start + 1);
    if (start == std::string::npos || end == std::string::npos) {
      return;
    }
    const std::string path = request.substr(start + 1, end - start - 1);

    Step step = Status(404);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto script = scripts_.find(path);
      requests_[path] = request;
      if (script != scripts_.end()) {
        const int index = counts_[path]++;
        step = script->second[std::min<size_t>(size_t(index), script->second.size() - 1)];
      }
    }

    const auto head = [&](int status, size_t length, const std::string& extra) {
      return "HTTP/1.1 " + std::to_string(status) + " Scripted\r\nContent-Length: " + std::to_string(length) +
             "\r\nConnection: close\r\n" + extra + "\r\n";
    };
    switch (step.kind) {
      case Step::Kind::kBody:
      case Step::Kind::kStatus:
        Send(client, head(step.status, step.body.size(), "") + step.body);
        break;
      case Step::Kind::kRedirect:
        Send(client, head(step.status, step.body.size(), "Location: " + step.location + "\r\n") + step.body);
        break;
      case Step::Kind::kCutShort:
        Send(client, head(200, step.body.size(), "") + step.body.substr(0, step.body.size() / 2));
        break;
      case Step::Kind::kStall:
        Send(client, head(200, step.body.size(), "") + step.body.substr(0, step.body.size() / 2));
        while (!stop_ && Readable(client, 50) == false) {
        }
        break;
      case Step::Kind::kNoLength:
        Send(client, "HTTP/1.1 200 Scripted\r\nConnection: close\r\n\r\n" + step.body);
        break;
      case Step::Kind::kChunked:
      case Step::Kind::kChunkedCut: {
        char size[32];
        std::snprintf(size, sizeof(size), "%zx\r\n", step.body.size());
        std::string text = "HTTP/1.1 200 Scripted\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n" +
                           std::string(size) + step.body;
        if (step.kind == Step::Kind::kChunked) {
          text += "\r\n0\r\n\r\n";
        } else {
          text.resize(text.size() - step.body.size() / 2);
        }
        Send(client, text);
        break;
      }
      case Step::Kind::kDrip:
        Send(client, head(200, step.body.size(), ""));
        for (size_t i = 0; i < step.body.size() && !stop_ && !Readable(client, 100); ++i) {
          Send(client, step.body.substr(i, 1));
        }
        break;
      case Step::Kind::kSilent:
        while (!stop_ && !Readable(client, 50)) {
        }
        break;
    }
  }

  Socket listener_ = kNoSocket;
  unsigned short port_ = 0;
  std::atomic<bool> stop_{false};
  std::thread thread_;
  std::mutex mutex_;
  std::map<std::string, std::vector<Step>> scripts_;
  std::map<std::string, int> counts_;
  std::map<std::string, std::string> requests_;
};

struct TempDir : TestTempDir {
    TempDir() : TestTempDir("aln-update-network-tests") {}
};

std::string MakeZip(const std::string& name, const std::string& content) {
  mz_zip_archive archive{};
  if (mz_zip_writer_init_heap(&archive, 0, 0) == MZ_FALSE ||
      mz_zip_writer_add_mem(&archive, name.c_str(), content.data(), content.size(), MZ_BEST_COMPRESSION) == MZ_FALSE) {
    return {};
  }
  void* data = nullptr;
  size_t size = 0;
  std::string result;
  if (mz_zip_writer_finalize_heap_archive(&archive, &data, &size) != MZ_FALSE) {
    result.assign(static_cast<const char*>(data), size);
    mz_free(data);
  }
  mz_zip_writer_end(&archive);
  return result;
}

constexpr const char* kPackageName = "Package-v1.1.0.zip";
constexpr const char* kChecksumName = "Package-v1.1.0.zip.sha256";

struct Fixture {
  Server server;
  TempDir temp;
  std::string package = MakeZip("app.exe", "new launcher");

  std::string ReleaseJson(bool with_digest) {
    const std::string digest = with_digest ? ",\"digest\":\"sha256:" + Sha256Hex(package) + "\"" : std::string();
    const std::string checksum = "{\"name\":\"" + std::string(kChecksumName) + "\",\"browser_download_url\":\"" +
                                 server.Url("/checksum") + "\",\"size\":100}";
    return "{\"tag_name\":\"v1.1.0\",\"draft\":false,\"prerelease\":false,\"html_url\":\"" + server.Url("/page") +
           "\",\"assets\":[{\"name\":\"" + kPackageName + "\",\"browser_download_url\":\"" + server.Url("/package") +
           "\",\"size\":" + std::to_string(package.size()) + digest + "}," + checksum + "]}";
  }

  UpdateConfig Config() {
    UpdateConfig config;
    config.current_version = "1.0.0";
    config.releases_url = server.Url("/release");
    config.user_agent = "update-network-tests";
    config.asset_name = [](const SemanticVersion&) { return std::string(kPackageName); };
    config.checksum_asset_name = [](const SemanticVersion&) { return std::string(kChecksumName); };
    config.install_dir = temp.path / "install";
    config.restart_executable = config.install_dir / "app.exe";
    config.required_staged_files = {"app.exe"};
    config.install_supported = true;
    config.url_filter = [this](const std::string& url) { return server.Allows(url); };
    config.connect_timeout_ms = 2000;
    config.receive_timeout_ms = 400;
    return config;
  }

  void ServeRelease(bool with_digest) { server.Script("/release", {Body(ReleaseJson(with_digest))}); }
  void ServeChecksum() { server.Script("/checksum", {Body(Sha256Hex(package) + "  " + kPackageName + "\n")}); }
};

bool Working(UpdateState state) {
  return state == UpdateState::kChecking || state == UpdateState::kDownloading || state == UpdateState::kVerifying;
}

// Polls like the launcher does until the controller leaves its working states, or the deadline passes.
UpdateSnapshot Settle(UpdateController& controller, int limit_ms = 15000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(limit_ms);
  do {
    controller.Poll();
    if (!Working(controller.snapshot().state) && !controller.Busy()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  } while (std::chrono::steady_clock::now() < deadline);
  return controller.snapshot();
}

UpdateSnapshot CheckAndSettle(UpdateController& controller) {
  controller.StartCheck(true);
  return Settle(controller);
}

UpdateSnapshot DownloadAndSettle(UpdateController& controller) {
  controller.StartDownload();
  return Settle(controller);
}

UpdateSnapshot RetryAndSettle(UpdateController& controller) {
  controller.Retry();
  return Settle(controller);
}

int Workspaces() {
  int count = 0;
  const std::string prefix = "trg-update-" + std::to_string(CurrentProcessId()) + "-";
  std::error_code ec;
  for (std::filesystem::directory_iterator it(std::filesystem::temp_directory_path(), ec), end; !ec && it != end;
       it.increment(ec)) {
    if (Utf8Path(it->path().filename()).rfind(prefix, 0) == 0) {
      ++count;
    }
  }
  return count;
}

void ExpectFailedWithRetry(const UpdateSnapshot& snapshot) {
  CHECK(snapshot.state == UpdateState::kFailed);
  CHECK(snapshot.retry_available);
  CHECK(!snapshot.error.empty());
}

void TestReleaseCheckFailures() {
  std::printf("release check failures\n");
  Fixture fixture;
  UpdateController controller(fixture.Config());

  fixture.server.Script("/release", {Status(504), Body(fixture.ReleaseJson(true))});
  UpdateSnapshot snapshot = CheckAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.retry_check);
  CHECK(snapshot.error.find("504") != std::string::npos);
  snapshot = RetryAndSettle(controller);
  CHECK(snapshot.state == UpdateState::kAvailable);
  CHECK(snapshot.latest_version == "1.1.0");
  CHECK(fixture.server.Requests("/release") == 2);

  Fixture closed;
  UpdateController closed_controller(closed.Config());
  closed.server.Script("/release", {CutShort(closed.ReleaseJson(true)), Body(closed.ReleaseJson(true))});
  snapshot = CheckAndSettle(closed_controller);
  ExpectFailedWithRetry(snapshot);
  snapshot = RetryAndSettle(closed_controller);
  CHECK(snapshot.state == UpdateState::kAvailable);

  Fixture stalled;
  UpdateController stalled_controller(stalled.Config());
  stalled.server.Script("/release", {Stall(stalled.ReleaseJson(true)), Body(stalled.ReleaseJson(true))});
  const auto started = std::chrono::steady_clock::now();
  snapshot = CheckAndSettle(stalled_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(10));
  snapshot = RetryAndSettle(stalled_controller);
  CHECK(snapshot.state == UpdateState::kAvailable);

  Fixture large;
  UpdateController large_controller(large.Config());
  large.server.Script("/release", {Body(std::string(size_t(5) << 20, ' '))});
  ExpectFailedWithRetry(CheckAndSettle(large_controller));
}

void TestChecksumFailures() {
  std::printf("checksum request failures\n");
  Fixture fixture;
  UpdateController controller(fixture.Config());
  fixture.ServeRelease(false);
  fixture.server.Script("/package", {Body(fixture.package)});
  fixture.server.Script("/checksum",
                        {Status(504), Body(Sha256Hex(fixture.package) + "  " + kPackageName + "\n")});
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);

  const int workspaces = Workspaces();
  UpdateSnapshot snapshot = DownloadAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(!snapshot.retry_check);
  CHECK(snapshot.error.find("504") != std::string::npos);
  CHECK(fixture.server.Requests("/package") == 0);
  CHECK(Workspaces() == workspaces);

  snapshot = RetryAndSettle(controller);
  CHECK(snapshot.state == UpdateState::kReadyToRestart);
  CHECK(fixture.server.Requests("/checksum") == 2);
}

void TestPackageFailures() {
  std::printf("package download failures\n");
  Fixture fixture;
  UpdateController controller(fixture.Config());
  fixture.ServeRelease(true);
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);

  fixture.server.Script("/package", {Status(504), Body(fixture.package)});
  const int workspaces = Workspaces();
  UpdateSnapshot snapshot = DownloadAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("504") != std::string::npos);
  CHECK(snapshot.progress < 0.0f);
  CHECK(Workspaces() == workspaces);
  snapshot = RetryAndSettle(controller);
  CHECK(snapshot.state == UpdateState::kReadyToRestart);

  Fixture closed;
  UpdateController closed_controller(closed.Config());
  closed.ServeRelease(true);
  CHECK(CheckAndSettle(closed_controller).state == UpdateState::kAvailable);
  closed.server.Script("/package", {CutShort(closed.package), CutShort(closed.package), Body(closed.package)});
  const int closed_workspaces = Workspaces();
  snapshot = DownloadAndSettle(closed_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(Workspaces() == closed_workspaces);
  snapshot = RetryAndSettle(closed_controller);
  ExpectFailedWithRetry(snapshot);
  snapshot = RetryAndSettle(closed_controller);
  CHECK(snapshot.state == UpdateState::kReadyToRestart);
  CHECK(closed.server.Requests("/package") == 3);

  Fixture stalled;
  UpdateController stalled_controller(stalled.Config());
  stalled.ServeRelease(true);
  CHECK(CheckAndSettle(stalled_controller).state == UpdateState::kAvailable);
  stalled.server.Script("/package", {Stall(stalled.package), Body(stalled.package)});
  const auto started = std::chrono::steady_clock::now();
  snapshot = DownloadAndSettle(stalled_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(!stalled_controller.Busy());
  CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(10));
  snapshot = RetryAndSettle(stalled_controller);
  CHECK(snapshot.state == UpdateState::kReadyToRestart);

  Fixture oversized;
  UpdateController oversized_controller(oversized.Config());
  oversized.ServeRelease(true);
  CHECK(CheckAndSettle(oversized_controller).state == UpdateState::kAvailable);
  oversized.server.Script("/package", {Body(std::string(size_t(2) << 20, 'x'))});
  ExpectFailedWithRetry(DownloadAndSettle(oversized_controller));

  Fixture corrupt;
  UpdateController corrupt_controller(corrupt.Config());
  corrupt.ServeRelease(true);
  CHECK(CheckAndSettle(corrupt_controller).state == UpdateState::kAvailable);
  std::string altered = corrupt.package;
  altered.back() = static_cast<char>(altered.back() ^ 0x55);
  corrupt.server.Script("/package", {Body(altered)});
  snapshot = DownloadAndSettle(corrupt_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("SHA-256") != std::string::npos);
}

void TestRedirects() {
  std::printf("redirects\n");
  Fixture fixture;
  UpdateController controller(fixture.Config());
  fixture.ServeRelease(true);
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);

  fixture.server.Script("/package", {Redirect(fixture.server.Url("/asset"))});
  fixture.server.Script("/asset", {Body(fixture.package)});
  CHECK(DownloadAndSettle(controller).state == UpdateState::kReadyToRestart);

  Fixture foreign;
  UpdateController foreign_controller(foreign.Config());
  foreign.ServeRelease(true);
  CHECK(CheckAndSettle(foreign_controller).state == UpdateState::kAvailable);
  foreign.server.Script("/package", {Redirect("http://localhost:1/package")});
  UpdateSnapshot snapshot = DownloadAndSettle(foreign_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("not allowed") != std::string::npos);

  Fixture loop;
  UpdateController loop_controller(loop.Config());
  loop.ServeRelease(true);
  CHECK(CheckAndSettle(loop_controller).state == UpdateState::kAvailable);
  loop.server.Script("/package", {Redirect(loop.server.Url("/package"))});
  snapshot = DownloadAndSettle(loop_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("redirected too many times") != std::string::npos);
  CHECK(loop.server.Requests("/package") == 6);

  Fixture malformed;
  UpdateController malformed_controller(malformed.Config());
  malformed.ServeRelease(true);
  CHECK(CheckAndSettle(malformed_controller).state == UpdateState::kAvailable);
  malformed.server.Script("/package", {Redirect("::not a url")});
  ExpectFailedWithRetry(DownloadAndSettle(malformed_controller));
}

void TestAddressPolicyInController() {
  std::printf("address policy in the controller\n");
  Fixture fixture;
  UpdateConfig config = fixture.Config();
  config.url_filter = nullptr;
  config.releases_url = "https://example.com/releases/latest";
  config.download_url_prefix = "https://github.com/saulob/alienation-pc/releases/download/";
  UpdateController controller(config);
  const UpdateSnapshot snapshot = CheckAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.retry_check);

  UpdateConfig http_config = fixture.Config();
  http_config.url_filter = nullptr;
  UpdateController http_controller(http_config);
  fixture.ServeRelease(true);
  ExpectFailedWithRetry(CheckAndSettle(http_controller));
  CHECK(fixture.server.Requests("/release") == 0);
}

class LogLines {
 public:
  std::function<void(std::string_view)> Sink() {
    return [this](std::string_view text) {
      std::lock_guard<std::mutex> lock(mutex_);
      lines_.emplace_back(text);
    };
  }
  bool Contains(const std::string& text) {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::any_of(lines_.begin(), lines_.end(),
                       [&](const std::string& line) { return line.find(text) != std::string::npos; });
  }

 private:
  std::mutex mutex_;
  std::vector<std::string> lines_;
};

// GitHub's latest-release address answers 404 until the first release is published.
void TestNoReleasePublished() {
  std::printf("no release published yet\n");
  for (const bool manual : {false, true}) {
    Fixture fixture;
    fixture.server.Script("/release", {Status(404)});
    LogLines log;
    UpdateConfig config = fixture.Config();
    config.log = log.Sink();
    UpdateController controller(config);
    controller.StartCheck(manual);
    UpdateSnapshot snapshot = Settle(controller);
    CHECK(snapshot.state == UpdateState::kNoUpdate);
    CHECK(snapshot.no_release);
    CHECK(snapshot.error.empty());
    CHECK(!snapshot.retry_available);
    CHECK(fixture.server.Requests("/release") == 1);
    CHECK(log.Contains("No release has been published yet"));
    CHECK(!log.Contains("failed"));
    CHECK(!log.Contains("404"));
    controller.StartCheck(true);
    snapshot = Settle(controller);
    CHECK(snapshot.state == UpdateState::kNoUpdate);
    CHECK(fixture.server.Requests("/release") == 1);
  }

  Fixture published;
  published.server.Script("/release", {Status(404), Body(published.ReleaseJson(true))});
  UpdateController before(published.Config());
  CHECK(CheckAndSettle(before).state == UpdateState::kNoUpdate);
  UpdateController after(published.Config());
  const UpdateSnapshot found = CheckAndSettle(after);
  CHECK(found.state == UpdateState::kAvailable);
  CHECK(!found.no_release);
  CHECK(found.latest_version == "1.1.0");

  for (const int status : {403, 500}) {
    Fixture limited;
    limited.server.Script("/release", {Status(status)});
    LogLines log;
    UpdateConfig config = limited.Config();
    config.log = log.Sink();
    UpdateController quiet(config);
    quiet.StartCheck(false);
    const UpdateSnapshot automatic = Settle(quiet);
    CHECK(automatic.state == UpdateState::kIdle);
    CHECK(!automatic.no_release);
    CHECK(log.Contains("Update check failed"));
    CHECK(log.Contains(std::to_string(status)));
    UpdateController asked(limited.Config());
    const UpdateSnapshot requested = CheckAndSettle(asked);
    ExpectFailedWithRetry(requested);
    CHECK(!requested.no_release);
  }

  Fixture missing;
  missing.ServeRelease(true);
  missing.server.Script("/package", {Status(404)});
  UpdateController package_controller(missing.Config());
  CHECK(CheckAndSettle(package_controller).state == UpdateState::kAvailable);
  const UpdateSnapshot download = DownloadAndSettle(package_controller);
  ExpectFailedWithRetry(download);
  CHECK(download.error.find("404") != std::string::npos);
}

void TestProductionConfig() {
  std::printf("production update address and asset names\n");
  TempDir temp;
  const UpdateConfig config = aln::MakeUpdateConfig(temp.path);
  CHECK(config.releases_url == "https://api.github.com/repos/saulob/alienation-pc/releases/latest");
  CHECK(config.download_url_prefix == "https://github.com/saulob/alienation-pc/releases/download/");
  CHECK(config.current_version == ALN_PORT_VERSION);
  CHECK(config.user_agent == std::string("AlienationPC-Updater/") + ALN_PORT_VERSION);
  CHECK(!config.url_filter);
  CHECK(UrlHostAllowed(config.releases_url, config.allowed_hosts));
  const std::optional<SemanticVersion> current = ParseVersion(ALN_PORT_VERSION);
  CHECK(current && current->stable());

  const SemanticVersion next = *ParseVersion("0.2.0");
#ifdef _WIN32
  CHECK(config.package_kind == UpdatePackageKind::kZip);
  CHECK(config.asset_name(next) == "AlienationPC-v0.2.0-windows-x64.zip");
  CHECK(config.checksum_asset_name(next) == "AlienationPC-v0.2.0-windows-x64.zip.sha256");
  CHECK(config.restart_executable.filename() == "alienation.exe");
#else
  CHECK(config.package_kind == UpdatePackageKind::kAppImage);
  CHECK(config.asset_name(next) == "AlienationPC-v0.2.0-x86_64.AppImage");
  CHECK(config.checksum_asset_name(next) == "AlienationPC-v0.2.0-x86_64.AppImage.sha256");
#endif
  const std::string asset = "https://github.com/saulob/alienation-pc/releases/download/v0.2.0/" + config.asset_name(next);
  CHECK(UrlAllowed(asset, config.allowed_hosts, config.download_url_prefix));
  CHECK(UrlHostAllowed("https://release-assets.githubusercontent.com/github-production-release-asset/1/2",
                       config.allowed_hosts));
  CHECK(!UrlAllowed("https://github.com/saulob/dragons-crown-pro-pc/releases/download/v0.2.0/" + config.asset_name(next),
                    config.allowed_hosts, config.download_url_prefix));
  CHECK(!UrlAllowed("http://github.com/saulob/alienation-pc/releases/download/v0.2.0/" + config.asset_name(next),
                    config.allowed_hosts, config.download_url_prefix));
  CHECK(!UrlHostAllowed("https://github.com.example.com/saulob/alienation-pc", config.allowed_hosts));
  CHECK(!UrlHostAllowed("https://user@github.com/saulob/alienation-pc", config.allowed_hosts));
}

void TestDerivedVersion() {
  std::printf("values derived from the project version\n");
  const std::optional<SemanticVersion> port = ParseVersion(ALN_PORT_VERSION);
  CHECK(port && port->stable() && port->CoreString() == ALN_PORT_VERSION);
  if (!port) return;
  const std::uint64_t resource[] = {ALN_VERSION_NUMBERS};
  CHECK(std::size(resource) == 4 && resource[0] == port->major && resource[1] == port->minor && resource[2] == port->patch &&
        resource[3] == 0);
  CHECK(std::string(ALN_VERSION_STRING) == ALN_PORT_VERSION);
  CHECK(std::string(ALN_FILE_VERSION_STRING) == port->CoreString() + ".0");
  CHECK(aln::net::port_version() == ALN_PORT_VERSION);

  TempDir temp;
  const std::string path = (temp.path / "header.log").string();
  std::FILE* log = std::fopen(path.c_str(), "wb");
  CHECK(log != nullptr);
  if (!log) return;
  aln_write_run_header(log, "STAMP", "COMMAND", "LOG", "ROOT");
  std::fclose(log);
  std::ifstream in(path, std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  CHECK(text == std::string("[run] STAMP\n[run] Alienation PC v") + ALN_PORT_VERSION +
                    "\n[run] COMMAND\n[run] log LOG\n[run] prepared root ROOT\n");

  // The online protocol, not the port version, decides who plays together; version 0.3.0 sends protocol 1 everywhere.
  CHECK(aln::net::online_compatible(1, "CUSA00062-1.06"));
  CHECK(!aln::net::online_compatible(1, "CUSA00062-1.00"));
  CHECK(!aln::net::online_compatible(1, "CUSA04430-1.00"));
}

void TestVersionTransitions() {
  std::printf("version transitions with the production asset names\n");
  TempDir temp;
  const UpdateConfig production = aln::MakeUpdateConfig(temp.path);
  const std::optional<SemanticVersion> port = ParseVersion(ALN_PORT_VERSION);
  CHECK(port.has_value());
  if (!port) return;
  const auto text = [](std::uint64_t major, std::uint64_t minor, std::uint64_t patch) {
    return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
  };
  const std::string current = port->CoreString();
  const std::string next_minor = "v" + text(port->major, port->minor + 1, 0);
  struct Transition {
    std::string installed, tag;
    UpdateState expected;
  };
  const Transition transitions[] = {
      {"0.2.2", "v" + current, UpdateState::kAvailable},
      {"0.3.0", "v" + current, UpdateState::kAvailable},
      {"0.3.0", current, UpdateState::kAvailable},
      {current, "v" + current, UpdateState::kNoUpdate},
      {current, current, UpdateState::kNoUpdate},
      {current, "v0.3.0", UpdateState::kNoUpdate},
      {current, "v" + text(port->major, port->minor, port->patch + 1), UpdateState::kAvailable},
      {current, next_minor, UpdateState::kAvailable},
      {current, "v" + text(port->major + 1, 0, 0), UpdateState::kAvailable},
      {current, next_minor + "-rc.1", UpdateState::kNoUpdate},
      {current, "latest", UpdateState::kFailed},
      {current, "v9.9", UpdateState::kFailed},
      {current, "v9.09.0", UpdateState::kFailed},
  };
  for (const Transition& transition : transitions) {
    Fixture fixture;
    const std::optional<SemanticVersion> offered = ParseVersion(transition.tag);
    const std::string package = offered ? production.asset_name(*offered) : std::string("package");
    const std::string checksum = offered ? production.checksum_asset_name(*offered) : std::string("checksum");
    fixture.server.Script("/release",
                          {Body("{\"tag_name\":\"" + transition.tag + "\",\"draft\":false,\"prerelease\":false,\"assets\":[{\"name\":\"" +
                                package + "\",\"browser_download_url\":\"" + fixture.server.Url("/package") +
                                "\",\"size\":10},{\"name\":\"" + checksum + "\",\"browser_download_url\":\"" +
                                fixture.server.Url("/checksum") + "\",\"size\":100}]}")});
    UpdateConfig config = fixture.Config();
    config.current_version = transition.installed;
    config.asset_name = production.asset_name;
    config.checksum_asset_name = production.checksum_asset_name;
    UpdateController controller(config);
    const UpdateSnapshot found = CheckAndSettle(controller);
    if (found.state != transition.expected) {
      std::printf("  transition %s -> %s\n", transition.installed.c_str(), transition.tag.c_str());
    }
    CHECK(found.state == transition.expected);
    CHECK(transition.expected != UpdateState::kAvailable || (offered && found.latest_version == offered->CoreString()));
  }

  Fixture unknown;
  unknown.ServeRelease(true);
  UpdateConfig config = unknown.Config();
  config.current_version = "unknown";
  UpdateController controller(config);
  const UpdateSnapshot refused = CheckAndSettle(controller);
  CHECK(refused.state == UpdateState::kFailed);
  CHECK(!refused.error.empty());
  CHECK(unknown.server.Requests("/release") == 0);
}

#ifndef _WIN32
std::string ReadAll(const std::filesystem::path& path) {
  std::FILE* file = std::fopen(path.c_str(), "rb");
  if (!file) {
    return {};
  }
  std::string text;
  char buffer[512];
  for (size_t count; (count = std::fread(buffer, 1, sizeof(buffer), file)) > 0;) {
    text.append(buffer, count);
  }
  std::fclose(file);
  return text;
}

void WriteExecutable(const std::filesystem::path& path, const std::string& text) {
  std::FILE* file = std::fopen(path.c_str(), "wb");
  if (file) {
    std::fwrite(text.data(), 1, text.size(), file);
    std::fclose(file);
  }
  chmod(path.c_str(), 0755);
}

bool WaitForFile(const std::filesystem::path& path) {
  for (int i = 0; i < 400 && ReadAll(path).find('\n') == std::string::npos; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return ReadAll(path).find('\n') != std::string::npos;
}

// The AppImage updater replaces the AppImage file the player started ($APPIMAGE), never a file inside its read-only
// mount, and starts that same file again. The running copy keeps reading the old file until it exits.
void TestAppImageReplacementAndRelaunch() {
  std::printf("AppImage replacement and relaunch\n");
  TempDir temp;
  const std::filesystem::path games = temp.path / "Games";
  const std::filesystem::path downloads = temp.path / "download";
  std::filesystem::create_directories(games);
  std::filesystem::create_directories(downloads);
  const std::filesystem::path installed = games / "AlienationPC-v0.1.0-x86_64.AppImage";
  const std::filesystem::path marker = games / "started.txt";
  WriteExecutable(installed, "#!/bin/sh\necho old\n");

  const char* previous = std::getenv("APPIMAGE");
  const std::string saved = previous ? previous : "";
  const char* previous_dir = std::getenv("APPDIR");
  const std::string saved_dir = previous_dir ? previous_dir : "";
  setenv("APPIMAGE", installed.c_str(), 1);
  unsetenv("APPDIR");
  std::filesystem::path found;
  CHECK(!HasOriginalAppImage(found));
  setenv("APPDIR", (temp.path / "elsewhere").c_str(), 1);
  CHECK(!HasOriginalAppImage(found));
  setenv("APPDIR", CurrentExecutablePath().parent_path().c_str(), 1);
  CHECK(HasOriginalAppImage(found));
  CHECK(found == std::filesystem::weakly_canonical(installed));
  const UpdateConfig config = aln::MakeUpdateConfig(temp.path / "mount" / "usr" / "bin");
  CHECK(config.install_supported);
  CHECK(config.appimage_path == found);
  CHECK(config.restart_executable == found);
  CHECK(!config.restart_arguments.empty() && config.restart_arguments.back() == "--launcher");
  CHECK(std::none_of(config.restart_arguments.begin(), config.restart_arguments.end(),
                     [](const std::string& a) { return a.rfind("--aln-skip-launcher", 0) == 0; }));

  const int running = open(installed.c_str(), O_RDONLY);
  CHECK(running >= 0);
  const std::filesystem::path update = downloads / "AlienationPC-v0.2.0-x86_64.AppImage";
  WriteExecutable(update, "#!/bin/sh\nprintf '%s %s\\n' \"$0\" \"$1\" > \"$(dirname \"$0\")/started.txt\"\n");
  std::string error;
  CHECK(ApplyAppImageUpdate(update, found, {"--launcher"}, error));
  CHECK(error.empty());
  CHECK(WaitForFile(marker));
  CHECK(ReadAll(marker) == Utf8Path(found) + " --launcher\n");
  CHECK(ReadAll(installed) == ReadAll(update));
  char old[64] = {};
  CHECK(running >= 0 && pread(running, old, sizeof(old) - 1, 0) > 0 && std::string(old).find("echo old") != std::string::npos);
  if (running >= 0) {
    close(running);
  }
  int leftovers = 0;
  for (const auto& entry : std::filesystem::directory_iterator(games)) {
    leftovers += Utf8Path(entry.path().filename()).find(".trg-update-") != std::string::npos;
  }
  CHECK(leftovers == 0);

  // A replacement that cannot start puts the previous AppImage back.
  const std::string before = ReadAll(installed);
  const std::filesystem::path broken = downloads / "broken.AppImage";
  WriteExecutable(broken, "not a program");
  CHECK(!ApplyAppImageUpdate(broken, found, {"--launcher"}, error));
  CHECK(!error.empty());
  CHECK(ReadAll(installed) == before);
  CHECK(!ApplyAppImageUpdate(found, found, {}, error));

  // What the disk answers to the flush of the new AppImage, and of the folder once it is in place.
  static int sync_error = 0;
  static bool sync_folder = false;
  SetUpdateSyncForTests([](int descriptor) {
    struct stat status {};
    const bool folder = fstat(descriptor, &status) == 0 && S_ISDIR(status.st_mode);
    if (sync_error == 0 || folder != sync_folder) {
      return 0;
    }
    errno = sync_error;
    return -1;
  });
  const auto beside = [&games] {
    int count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(games)) {
      count += Utf8Path(entry.path().filename()).find(".trg-update-") != std::string::npos;
    }
    return count;
  };
  WriteExecutable(installed, "#!/bin/sh\necho older\n");
  const std::string older = ReadAll(installed);
  for (const int failure : {EIO, ENOSPC, EROFS, EDQUOT, EACCES, EPERM, EBADF, EINTR}) {
    sync_error = failure;
    CHECK(!ApplyAppImageUpdate(update, found, {"--launcher"}, error));
    CHECK(!error.empty() && ReadAll(installed) == older && beside() == 0);
  }
  for (const int unsupported : {EINVAL, ENOSYS, ENOTSUP, EOPNOTSUPP}) {
    sync_error = unsupported;
    CHECK(ApplyAppImageUpdate(update, found, {"--launcher"}, error));
    CHECK(ReadAll(installed) == ReadAll(update) && beside() == 0);
  }
  sync_error = EIO;
  sync_folder = true;
  CHECK(ApplyAppImageUpdate(update, found, {"--launcher"}, error));
  CHECK(ReadAll(installed) == ReadAll(update) && beside() == 1);
  SetUpdateSyncForTests(nullptr);

  if (previous) {
    setenv("APPIMAGE", saved.c_str(), 1);
  } else {
    unsetenv("APPIMAGE");
  }
  if (previous_dir) {
    setenv("APPDIR", saved_dir.c_str(), 1);
  } else {
    unsetenv("APPDIR");
  }
  CHECK(!HasOriginalAppImage(found) || previous);
}
#endif

void TestTransportTimeouts() {
  std::printf("transport timeouts\n");
  Fixture fixture;
  trg::HttpOptions options;
  options.receive_timeout_ms = 300;
  options.total_timeout_ms = 3000;
  options.allow_url = [&](const std::string& url) { return fixture.server.Allows(url); };

  std::string out;
  fixture.server.Script("/slow", {Stall("0123456789")});
  const auto started = std::chrono::steady_clock::now();
  CHECK(!trg::HttpGet(fixture.server.Url("/slow"), out, nullptr, options).empty());
  CHECK(out.empty());
  CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(3));

  fixture.server.Script("/ok", {Body("hello")});
  CHECK(trg::HttpGet(fixture.server.Url("/ok"), out, nullptr, options).empty());
  CHECK(out == "hello");
  CHECK(!trg::HttpGet("http://127.0.0.1:1/ok", out, nullptr, options).empty());
}

struct Fetched {
  std::string error;
  std::string body;
  trg::HttpReport report;
  long long elapsed_ms = 0;
};

long long MillisecondsSince(std::chrono::steady_clock::time_point started) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
}

Fetched Fetch(const std::string& url, trg::HttpOptions options) {
  Fetched result;
  options.report = &result.report;
  const auto started = std::chrono::steady_clock::now();
  result.error = trg::HttpGet(url, result.body, nullptr, options);
  result.elapsed_ms = MillisecondsSince(started);
  return result;
}

trg::HttpOptions LoopbackOptions(Server& server) {
  trg::HttpOptions options;
  options.connect_timeout_ms = 2000;
  options.receive_timeout_ms = 400;
  options.total_timeout_ms = 10000;
  options.allow_url = [&server](const std::string& url) { return server.Allows(url); };
  return options;
}

bool WaitForRequest(Server& server, const std::string& path, int count = 1) {
  for (int i = 0; i < 500 && server.Requests(path) < count; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return server.Requests(path) >= count;
}

std::string LowerText(std::string text) {
  for (char& c : text) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return text;
}

std::string ReadText(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

void WriteText(const std::filesystem::path& path, const std::string& text) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file << text;
}

void TestStatusClassification() {
  std::printf("HTTP status classification\n");
  Server server;
  for (const int status : {408, 429, 500, 502, 503, 504, 400, 401, 403, 404, 410}) {
    const std::string path = "/status" + std::to_string(status);
    server.Script(path, {Status(status)});
    const Fetched fetched = Fetch(server.Url(path), LoopbackOptions(server));
    const bool transient = status == 408 || status == 429 || status >= 500;
    CHECK(fetched.error.find(std::to_string(status)) != std::string::npos);
    CHECK(fetched.report.status == status);
    CHECK(fetched.report.transient == transient);
    CHECK(!fetched.report.timed_out && !fetched.report.cancelled && !fetched.report.interrupted);
    CHECK(fetched.body.empty());
    CHECK(server.Requests(path) == 1);
  }

  // A transient answer offers a retry; it is never repeated on its own.
  Fixture fixture;
  UpdateController controller(fixture.Config());
  fixture.ServeRelease(true);
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
  fixture.server.Script("/package", {Status(429), Body(fixture.package)});
  const UpdateSnapshot snapshot = DownloadAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("429") != std::string::npos);
  CHECK(fixture.server.Requests("/package") == 1);
  CHECK(RetryAndSettle(controller).state == UpdateState::kReadyToRestart);
  CHECK(controller.snapshot().error.empty());
  CHECK(fixture.server.Requests("/package") == 2);
}

void TestContentLength() {
  std::printf("content length and size limits\n");
  Server server;
  const auto get = [&server](const std::string& path, Step step, long long max_bytes = 0) {
    server.Script(path, {std::move(step)});
    trg::HttpOptions options = LoopbackOptions(server);
    options.max_bytes = max_bytes;
    return Fetch(server.Url(path), options);
  };

  const Fetched exact = get("/exact", Body("hello"));
  CHECK(exact.error.empty() && exact.body == "hello" && exact.report.bytes == 5);
  const Fetched empty = get("/empty", Body(""));
  CHECK(empty.error.empty() && empty.body.empty() && empty.report.bytes == 0);
  const Fetched unsized = get("/unsized", NoLength("no length"));
  CHECK(unsized.error.empty() && unsized.body == "no length");
  const Fetched chunked = get("/chunked", Chunked("chunked body"));
  CHECK(chunked.error.empty() && chunked.body == "chunked body");

  const Fetched cut = get("/cut", CutShort("0123456789"));
  CHECK(!cut.error.empty() && cut.body.empty());
  CHECK(cut.report.interrupted && cut.report.transient && !cut.report.timed_out);
  const Fetched chunk_cut = get("/chunk-cut", ChunkedCut("0123456789abcdef"));
  CHECK(!chunk_cut.error.empty() && chunk_cut.body.empty());

  CHECK(get("/limit", Body("12345"), 5).error.empty());
  const Fetched over = get("/over", Body("123456"), 5);
  CHECK(over.error.find("more data") != std::string::npos && over.body.empty() && over.report.bytes == 0);
  const Fetched unsized_over = get("/unsized-over", NoLength(std::string(200000, 'x')), 100000);
  CHECK(unsized_over.error.find("more data") != std::string::npos && unsized_over.body.empty());
  CHECK(unsized_over.report.bytes <= 100000);
  const Fetched chunked_over = get("/chunked-over", Chunked(std::string(200000, 'x')), 100000);
  CHECK(chunked_over.error.find("more data") != std::string::npos && chunked_over.body.empty());
  CHECK(chunked_over.report.bytes <= 100000);
}

void TestStalledResponses() {
  std::printf("stalled and slow responses\n");
  Server server;
  trg::HttpOptions options = LoopbackOptions(server);
  options.connect_timeout_ms = 300;
  options.receive_timeout_ms = 300;
  options.total_timeout_ms = 5000;
  server.Script("/silent", {Silent()});
  const Fetched silent = Fetch(server.Url("/silent"), options);
  CHECK(!silent.error.empty() && silent.report.timed_out && silent.report.transient);
  CHECK(silent.report.status == 0 && silent.body.empty());
  CHECK(silent.elapsed_ms < 3000);

  // Bytes inside the receive timeout cannot outlast the total timeout, which also covers the redirect before them.
  options.receive_timeout_ms = 1000;
  options.total_timeout_ms = 1200;
  server.Script("/to-drip", {Redirect(server.Url("/drip"))});
  server.Script("/drip", {Drip(std::string(100, 'x'))});
  const Fetched drip = Fetch(server.Url("/to-drip"), options);
  CHECK(!drip.error.empty() && drip.report.timed_out && drip.body.empty());
  CHECK(drip.report.redirects == 1);
  CHECK(drip.elapsed_ms >= 1000 && drip.elapsed_ms < 4000);
}

void TestCancellation() {
  std::printf("cancellation\n");
  Server server;
  trg::HttpOptions options = LoopbackOptions(server);
  options.receive_timeout_ms = 20000;
  options.total_timeout_ms = 0;
  server.Script("/cancel-silent", {Silent()});
  server.Script("/cancel-stall", {Stall(std::string(1000, 'x'))});
  for (const std::string path : {"/cancel-silent", "/cancel-stall"}) {
    trg::HttpReport report;
    trg::HttpOptions cancellable = options;
    cancellable.report = &report;
    std::string body;
    const std::string url = server.Url(path);
    trg::Task task;
    CHECK(task.Start("cancel", [&](trg::Task& self) { return trg::HttpGet(url, body, &self, cancellable); }));
    CHECK(WaitForRequest(server, path));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto started = std::chrono::steady_clock::now();
    task.Cancel();
    while (task.running() && MillisecondsSince(started) < 5000) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(MillisecondsSince(started) < 2000);
    CHECK(task.Finish() == trg::Task::State::kCancelled);
    CHECK(report.cancelled && !report.timed_out);
    CHECK(body.empty());
  }

  Fixture fixture;
  UpdateConfig config = fixture.Config();
  config.receive_timeout_ms = 20000;
  fixture.ServeRelease(true);
  fixture.server.Script("/package", {Stall(fixture.package), Body(fixture.package)});
  const int workspaces = Workspaces();
  {
    UpdateController controller(config);
    CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
    controller.StartDownload();
    CHECK(WaitForRequest(fixture.server, "/package"));
    controller.Poll();
    CHECK(controller.Busy() && controller.snapshot().state == UpdateState::kDownloading);
    CHECK(Workspaces() == workspaces + 1);
    controller.StartDownload();
    controller.Retry();
    CHECK(fixture.server.Requests("/package") == 1);
    const auto started = std::chrono::steady_clock::now();
    controller.Cancel();
    const UpdateSnapshot cancelled = Settle(controller, 5000);
    CHECK(MillisecondsSince(started) < 2000);
    ExpectFailedWithRetry(cancelled);
    CHECK(Workspaces() == workspaces);
    const UpdateSnapshot retried = RetryAndSettle(controller);
    CHECK(retried.state == UpdateState::kReadyToRestart && retried.error.empty());
#ifndef _WIN32
    std::error_code ec;
    const std::string prefix = "trg-update-" + std::to_string(CurrentProcessId()) + "-";
    for (std::filesystem::directory_iterator it(std::filesystem::temp_directory_path(), ec), end; !ec && it != end;
         it.increment(ec)) {
      if (Utf8Path(it->path().filename()).rfind(prefix, 0) == 0) {
        const std::filesystem::perms others = std::filesystem::perms::group_all | std::filesystem::perms::others_all;
        CHECK((std::filesystem::symlink_status(it->path()).permissions() & others) == std::filesystem::perms::none);
      }
    }
#endif
  }
  CHECK(Workspaces() == workspaces);

  // Closing the launcher mid-download: the destructor stops the transfer and removes the workspace.
  Fixture closing;
  UpdateConfig closing_config = closing.Config();
  closing_config.receive_timeout_ms = 20000;
  closing.ServeRelease(true);
  closing.server.Script("/package", {Stall(closing.package)});
  auto started = std::chrono::steady_clock::now();
  {
    UpdateController controller(closing_config);
    CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
    controller.StartDownload();
    CHECK(WaitForRequest(closing.server, "/package"));
    started = std::chrono::steady_clock::now();
  }
  CHECK(MillisecondsSince(started) < 2000);
  CHECK(Workspaces() == workspaces);
}

void TestDownloadFileDestination() {
  std::printf("download file, .part and the previous file\n");
  Server server;
  TempDir temp;
  trg::HttpOptions options = LoopbackOptions(server);
  const std::filesystem::path target = temp.path / "asset.bin";
  const std::filesystem::path part = temp.path / "asset.bin.part";
  const auto download = [&](const std::string& path, Step step, const std::filesystem::path& destination) {
    server.Script(path, {std::move(step)});
    trg::Task task;
    return trg::DownloadFile(task, server.Url(path), Utf8Path(destination), options);
  };
  WriteText(target, "previous");

  CHECK(!download("/cut", CutShort("replacement"), target).empty());
  CHECK(ReadText(target) == "previous" && !std::filesystem::exists(part));
  CHECK(download("/missing", Status(404), target).find("404") != std::string::npos);
  CHECK(ReadText(target) == "previous" && !std::filesystem::exists(part));
  options.max_bytes = 4;
  CHECK(!download("/large", Body("replacement"), target).empty());
  CHECK(ReadText(target) == "previous" && !std::filesystem::exists(part));
  options.max_bytes = 0;

  WriteText(part, "stale part from an earlier run");
  CHECK(download("/ok", Body("replacement"), target).empty());
  CHECK(ReadText(target) == "replacement" && !std::filesystem::exists(part));

  CHECK(!download("/ok", Body("replacement"), temp.path / "missing" / "asset.bin").empty());
  CHECK(!std::filesystem::exists(temp.path / "missing"));

  // The destination cannot be replaced (it is a folder): the folder stays, the .part goes.
  const std::filesystem::path blocked = temp.path / "blocked";
  std::filesystem::create_directories(blocked / "keep");
  CHECK(!download("/ok", Body("replacement"), blocked).empty());
  CHECK(std::filesystem::is_directory(blocked / "keep"));
  CHECK(!std::filesystem::exists(temp.path / "blocked.part"));

  options.receive_timeout_ms = 20000;
  server.Script("/stall", {Stall(std::string(1000, 'y'))});
  trg::Task task;
  std::thread canceller([&] {
    WaitForRequest(server, "/stall");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    task.Cancel();
  });
  const std::string cancelled = trg::DownloadFile(task, server.Url("/stall"), Utf8Path(target), options);
  canceller.join();
  CHECK(cancelled == "Cancelled.");
  CHECK(ReadText(target) == "replacement" && !std::filesystem::exists(part));
}

void TestRedirectTargets() {
  std::printf("redirect targets and request headers\n");
  Server first;
  Server second;
  trg::HttpOptions options = LoopbackOptions(first);
  options.allow_url = [&](const std::string& url) { return first.Allows(url) || second.Allows(url); };
  options.headers = {{"Authorization", "Bearer test-secret"}, {"X-Custom-Token", "token-value"}};

  first.Script("/dir/relative", {Redirect("target")});
  first.Script("/dir/target", {Body("target")});
  const Fetched relative = Fetch(first.Url("/dir/relative"), options);
  CHECK(relative.error.empty() && relative.body == "target" && relative.report.redirects == 1);
  first.Script("/rooted", {Redirect("/dir/target")});
  CHECK(Fetch(first.Url("/rooted"), options).body == "target");

  first.Script("/same", {Redirect(first.Url("/same-target"))});
  first.Script("/same-target", {Body("same")});
  CHECK(Fetch(first.Url("/same"), options).body == "same");
  CHECK(first.LastRequest("/same-target").find("Bearer test-secret") != std::string::npos);

  // Another origin (here another port) gets none of the caller's headers.
  first.Script("/cross", {Redirect(second.Url("/cross-target"))});
  second.Script("/cross-target", {Body("cross")});
  const Fetched cross = Fetch(first.Url("/cross"), options);
  CHECK(cross.error.empty() && cross.body == "cross");
  CHECK(first.LastRequest("/cross").find("Bearer test-secret") != std::string::npos);
  const std::string forwarded = LowerText(second.LastRequest("/cross-target"));
  CHECK(!forwarded.empty());
  CHECK(forwarded.find("authorization") == std::string::npos);
  CHECK(forwarded.find("test-secret") == std::string::npos);
  CHECK(forwarded.find("x-custom-token") == std::string::npos);
  CHECK(forwarded.find("cookie") == std::string::npos);

  trg::HttpOptions first_only = options;
  first_only.allow_url = [&](const std::string& url) { return first.Allows(url); };
  first.Script("/escape", {Redirect(second.Url("/never"))});
  CHECK(Fetch(first.Url("/escape"), first_only).error.find("not allowed") != std::string::npos);
  CHECK(second.Requests("/never") == 0);

  // A redirect page large enough to be streamed never ends up in front of the real body.
  first.Script("/big-redirect", {RedirectWithBody(first.Url("/dir/target"), std::string(200000, 'r'))});
  const Fetched big = Fetch(first.Url("/big-redirect"), options);
  CHECK(big.error.empty() ? big.body == "target" : big.body.empty());
#ifndef _WIN32
  CHECK(!big.error.empty());
#endif

  options.max_redirects = 2;
  first.Script("/two", {Redirect("/one")});
  first.Script("/one", {Redirect("/dir/target")});
  CHECK(Fetch(first.Url("/two"), options).body == "target");
  first.Script("/three", {Redirect("/two")});
  const Fetched three = Fetch(first.Url("/three"), options);
  CHECK(three.error.find("redirected too many times") != std::string::npos && three.report.redirects == 2);
}

#ifndef _WIN32
// A .curlrc could turn off certificate checks, follow redirects or send the body elsewhere.
void TestCurlIgnoresUserConfig() {
  std::printf("curl ignores the user's .curlrc\n");
  Server server;
  TempDir temp;
  const std::filesystem::path captured = temp.path / "captured";
  WriteText(temp.path / ".curlrc", "output = \"" + Utf8Path(captured) + "\"\nheader = \"X-From-Curlrc: 1\"\n");
  const char* previous = std::getenv("CURL_HOME");
  const std::string saved = previous ? previous : "";
  setenv("CURL_HOME", temp.path.c_str(), 1);
  server.Script("/ok", {Body("hello")});
  const Fetched fetched = Fetch(server.Url("/ok"), LoopbackOptions(server));
  if (previous) {
    setenv("CURL_HOME", saved.c_str(), 1);
  } else {
    unsetenv("CURL_HOME");
  }
  CHECK(fetched.error.empty() && fetched.body == "hello");
  CHECK(!std::filesystem::exists(captured));
  CHECK(server.LastRequest("/ok").find("X-From-Curlrc") == std::string::npos);
}
#endif

#ifndef _WIN32
// A stand-in curl first on PATH: it runs through the real spawn, pipes and result-line parsing of the transport.
class FakeCurl {
 public:
  FakeCurl() {
    WriteText(dir_.path / "curl",
              "#!/bin/sh\n"
              "dir=$(dirname \"$0\")\n"
              "echo $$ > \"$dir/pid.tmp\" && mv \"$dir/pid.tmp\" \"$dir/pid\"\n"
              "case $(cat \"$dir/mode\") in\n"
              "  ok) cat \"$dir/body\"; printf 'ALNHTTP 200 \\n' >&2 ;;\n"
              "  status0) cat \"$dir/body\"; printf 'ALNHTTP 000 \\n' >&2 ;;\n"
              "  unmarked) cat \"$dir/body\" ;;\n"
              "  hang) exec sleep 5 ;;\n"
              "esac\n");
    chmod((dir_.path / "curl").c_str(), 0755);
    const char* path = std::getenv("PATH");
    saved_path_ = path ? path : "";
    setenv("PATH", (Utf8Path(dir_.path) + ":" + saved_path_).c_str(), 1);
  }
  ~FakeCurl() { setenv("PATH", saved_path_.c_str(), 1); }

  void Mode(const std::string& mode) {
    std::error_code ec;
    std::filesystem::remove(PidFile(), ec);
    WriteText(dir_.path / "mode", mode);
  }
  void Body(const std::string& body) { WriteText(dir_.path / "body", body); }
  std::filesystem::path PidFile() const { return dir_.path / "pid"; }
  pid_t Pid() const { return static_cast<pid_t>(std::atol(ReadText(PidFile()).c_str())); }

 private:
  TempDir dir_;
  std::string saved_path_;
};

bool Reaped(pid_t pid) { return pid > 0 && kill(pid, 0) == -1 && errno == ESRCH; }

constexpr const char* kFakeUrl = "http://127.0.0.1:9/file";

// curl ending with exit code 0 but no HTTP status (000, or no result line at all) is not a download.
void TestCurlWithoutStatus() {
  std::printf("curl exit 0 without an HTTP status\n");
  FakeCurl curl;
  curl.Body("not a response");
  trg::HttpOptions options;
  options.total_timeout_ms = 5000;
  for (const char* mode : {"status0", "unmarked"}) {
    curl.Mode(mode);
    std::vector<std::string> lines;
    trg::HttpOptions logged = options;
    logged.log = [&lines](const std::string& line) { lines.push_back(line); };
    const Fetched fetched = Fetch(kFakeUrl, logged);
    CHECK(!fetched.error.empty() && fetched.body.empty());
    CHECK(fetched.report.status == 0);
    CHECK(std::any_of(lines.begin(), lines.end(), [](const std::string& line) {
      return line.find("http request: failed") != std::string::npos && line.find("status=0") != std::string::npos;
    }));
    CHECK(Reaped(curl.Pid()));
  }
  curl.Mode("ok");
  const Fetched answered = Fetch(kFakeUrl, options);
  CHECK(answered.error.empty() && answered.body == "not a response" && answered.report.status == 200);

  TempDir temp;
  const std::filesystem::path target = temp.path / "asset.bin";
  WriteText(target, "previous");
  curl.Mode("status0");
  trg::Task task;
  CHECK(!trg::DownloadFile(task, kFakeUrl, Utf8Path(target), options).empty());
  CHECK(ReadText(target) == "previous" && !std::filesystem::exists(temp.path / "asset.bin.part"));

  Fixture fixture;
  const std::filesystem::path release = fixture.temp.path / "release.json";
  WriteText(release, fixture.ReleaseJson(true));
  LogLines log;
  UpdateConfig config = fixture.Config();
  config.release_json_override = release;
  config.log = log.Sink();
  UpdateController controller(config);
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
  curl.Body(fixture.package);
  const int workspaces = Workspaces();
  UpdateSnapshot snapshot = DownloadAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(!snapshot.retry_check);
  CHECK(Workspaces() == workspaces);
  CHECK(log.Contains("http update package: failed") && log.Contains("status=0"));
  CHECK(log.Contains("Update error: " + snapshot.error));
  CHECK(fixture.server.Requests("/package") == 0);
  curl.Mode("ok");
  snapshot = RetryAndSettle(controller);
  CHECK(snapshot.state == UpdateState::kReadyToRestart && snapshot.error.empty());
}

// A failing poll() returns at once and curl is killed and reaped, never waited for while its output is unread.
void TestCurlPollFailures() {
  std::printf("curl transport: poll failures, interruptions and teardown\n");
  FakeCurl curl;
  curl.Body("hello");
  trg::HttpOptions options;
  options.receive_timeout_ms = 20000;

  curl.Mode("hang");
  g_poll_fail_after = curl.PidFile();
  g_poll_fault = PollFault::kFail;
  const Fetched failed = Fetch(kFakeUrl, options);
  g_poll_fault = PollFault::kNone;
  CHECK(!failed.error.empty() && failed.body.empty());
  CHECK(failed.report.system_error == ENOMEM && failed.report.transient && !failed.report.timed_out);
  CHECK(failed.elapsed_ms < 2000);
  CHECK(Reaped(curl.Pid()));

  curl.Mode("ok");
  g_poll_interrupts = 3;
  g_poll_fault = PollFault::kInterrupt;
  const Fetched interrupted = Fetch(kFakeUrl, options);
  g_poll_fault = PollFault::kNone;
  CHECK(g_poll_interrupts.load() < 0);
  CHECK(interrupted.error.empty() && interrupted.body == "hello");
  CHECK(Reaped(curl.Pid()));

  curl.Mode("hang");
  options.connect_timeout_ms = 300;
  options.receive_timeout_ms = 300;
  options.total_timeout_ms = 1000;
  const Fetched stalled = Fetch(kFakeUrl, options);
  CHECK(stalled.report.timed_out && stalled.elapsed_ms < 2000);
  CHECK(Reaped(curl.Pid()));
}
#endif

}  // namespace

// The stale workspace cleanup runs off the caller's thread: a slow one never delays the controller (the launcher builds
// it before its first frame), and the real one still removes only stale trg-update-* folders of the temporary root.
void SetTemporaryRoot(const std::filesystem::path& root) {
#ifdef _WIN32
  _wputenv_s(L"TMP", root.wstring().c_str());
  _wputenv_s(L"TEMP", root.wstring().c_str());
#else
  setenv("TMPDIR", root.string().c_str(), 1);
#endif
}

void TestWorkspaceCleanupOffThread() {
  {
    std::atomic<bool> ran{false};
    UpdateConfig config;
    config.current_version = "1.0.0";
    config.workspace_cleanup = [&ran] {
      std::this_thread::sleep_for(std::chrono::milliseconds(1500));
      ran = true;
    };
    const auto started = std::chrono::steady_clock::now();
    {
      UpdateController controller(config);
      CHECK(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(500));
      CHECK(!ran);
    }
    for (int i = 0; i < 100 && !ran; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(ran);
  }

  std::error_code ec;
  const std::filesystem::path system_temp = std::filesystem::temp_directory_path(ec);
  CHECK(!ec && system_temp.is_absolute());
  if (ec || !system_temp.is_absolute()) return;
  const TestTempDir workspace("aln-workspace-cleanup");
  const auto& root = workspace.path;
  std::filesystem::create_directories(root / "trg-update-stale" / "inner", ec);
  std::filesystem::create_directories(root / "trg-update-fresh", ec);
  std::filesystem::create_directories(root / "other-stale", ec);
  const auto old = std::filesystem::file_time_type::clock::now() - std::chrono::hours(48);
  std::filesystem::last_write_time(root / "trg-update-stale", old, ec);
  std::filesystem::last_write_time(root / "other-stale", old, ec);
  SetTemporaryRoot(root);
  {
    UpdateConfig config;
    config.current_version = "1.0.0";
    UpdateController controller(config);
    for (int i = 0; i < 100 && std::filesystem::exists(root / "trg-update-stale"); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  CHECK(!std::filesystem::exists(root / "trg-update-stale"));
  CHECK(std::filesystem::exists(root / "trg-update-fresh") && std::filesystem::exists(root / "other-stale"));

  // The scan never outlives the controller: once it is destroyed nothing more is removed.
  for (int i = 0; i < 3000; ++i) {
    const std::filesystem::path stale = root / ("trg-update-many-" + std::to_string(i));
    std::filesystem::create_directories(stale, ec);
    std::filesystem::last_write_time(stale, old, ec);
  }
  const auto stale_left = [&] {
    size_t count = 0;
    std::error_code walk;
    for (std::filesystem::directory_iterator it(root, walk), end; !walk && it != end; it.increment(walk)) {
      count += it->path().filename().string().rfind("trg-update-many-", 0) == 0;
    }
    return count;
  };
  {
    UpdateConfig config;
    config.current_version = "1.0.0";
    UpdateController controller(config);
  }
  const size_t after_destroy = stale_left();
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  CHECK(stale_left() == after_destroy);
  SetTemporaryRoot(system_temp);

  // An exception from the scan ends neither the process nor the controller.
  {
    std::atomic<bool> ran{false};
    UpdateConfig config;
    config.current_version = "1.0.0";
    config.workspace_cleanup = [&ran] {
      ran = true;
      throw std::runtime_error("unreadable temporary entry");
    };
    {
      UpdateController controller(config);
      CHECK(controller.snapshot().current_version == "1.0.0");
    }
    CHECK(ran);
  }
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  TestReleaseCheckFailures();
  TestChecksumFailures();
  TestPackageFailures();
  TestRedirects();
  TestAddressPolicyInController();
  TestNoReleasePublished();
  TestProductionConfig();
  TestDerivedVersion();
  TestVersionTransitions();
#ifndef _WIN32
  TestAppImageReplacementAndRelaunch();
#endif
  TestTransportTimeouts();
  TestStatusClassification();
  TestContentLength();
  TestStalledResponses();
  TestCancellation();
  TestDownloadFileDestination();
  TestRedirectTargets();
  TestWorkspaceCleanupOffThread();
#ifndef _WIN32
  TestCurlIgnoresUserConfig();
  TestCurlWithoutStatus();
  TestCurlPollFailures();
#endif
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
