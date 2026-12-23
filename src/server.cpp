#include <functional>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <queue>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <algorithm>
#ifdef _WIN32
  #ifndef NOMINMAX
  #define NOMINMAX
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  using socket_t = SOCKET;
  constexpr socket_t invalid_socket_value = INVALID_SOCKET;
  static void close_socket(socket_t s) { closesocket(s); }
#else
  #include <arpa/inet.h>
  #include <netinet/in.h>
  #include <sys/socket.h>
  #include <unistd.h>
  using socket_t = int;
  constexpr socket_t invalid_socket_value = -1;
  static void close_socket(socket_t s) { close(s); }
#endif

using Clock = std::chrono::steady_clock;
std::atomic<bool> running{true};
void on_signal(int) { running = false; }

struct Telemetry {
    std::string vehicle;
    long long sequence{};
    double speed{};
    double battery{};
    double latitude{};
    double longitude{};
    long long sent_at_ms{};
    Clock::time_point received_at{};
};

class ThreadPool {
public:
    explicit ThreadPool(std::size_t count) {
        count = std::max<std::size_t>(1, count);
        for (std::size_t i = 0; i < count; ++i) {
            workers_.emplace_back([this] {
                for (;;) {
                    std::function<void()> task;
                    {
                        std::unique_lock<std::mutex> lock(mutex_);
                        ready_.wait(lock, [this] { return stopping_ || !tasks_.empty(); });
                        if (stopping_ && tasks_.empty()) return;
                        task = std::move(tasks_.front());
                        tasks_.pop();
                    }
                    task();
                }
            });
        }
    }
    ~ThreadPool() { stop(); }
    void enqueue(std::function<void()> task) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) return;
            tasks_.push(std::move(task));
        }
        ready_.notify_one();
    }
    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) return;
            stopping_ = true;
        }
        ready_.notify_all();
        for (auto& worker : workers_) if (worker.joinable()) worker.join();
        workers_.clear();
    }
private:
    std::vector<std::thread> workers_;
    std::queue<std::function<void()>> tasks_;
    std::mutex mutex_;
    std::condition_variable ready_;
    bool stopping_{false};
};

std::mutex log_mutex;
std::ofstream log_file;
std::atomic<unsigned long long> processed{0};
std::atomic<unsigned long long> invalid{0};
std::atomic<long long> total_latency_us{0};
std::atomic<long long> max_latency_us{0};

bool parse_record(const std::string& line, Telemetry& t) {
    std::istringstream in(line);
    std::string field;
    try {
        if (!std::getline(in, t.vehicle, ',')) return false;
        if (!std::getline(in, field, ',')) return false; t.sequence = std::stoll(field);
        if (!std::getline(in, field, ',')) return false; t.speed = std::stod(field);
        if (!std::getline(in, field, ',')) return false; t.battery = std::stod(field);
        if (!std::getline(in, field, ',')) return false; t.latitude = std::stod(field);
        if (!std::getline(in, field, ',')) return false; t.longitude = std::stod(field);
        if (!std::getline(in, field, ',')) return false; t.sent_at_ms = std::stoll(field);
        return !t.vehicle.empty();
    } catch (...) { return false; }
}

void process_record(Telemetry t) {
    const auto now = Clock::now();
    const auto latency = std::chrono::duration_cast<std::chrono::microseconds>(now - t.received_at).count();
    total_latency_us.fetch_add(latency, std::memory_order_relaxed);
    auto previous = max_latency_us.load(std::memory_order_relaxed);
    while (latency > previous && !max_latency_us.compare_exchange_weak(previous, latency)) {}
    {
        std::lock_guard<std::mutex> lock(log_mutex);
        log_file << t.vehicle << ',' << t.sequence << ',' << std::fixed << std::setprecision(2)
                 << t.speed << ',' << t.battery << ',' << t.latitude << ',' << t.longitude
                 << ',' << t.sent_at_ms << ',' << latency << '\n';
    }
    processed.fetch_add(1, std::memory_order_relaxed);
}

void handle_client(socket_t client, ThreadPool& pool) {
    std::string buffer;
    char chunk[2048];
    while (running) {
#ifdef _WIN32
        int n = recv(client, chunk, static_cast<int>(sizeof(chunk)), 0);
#else
        ssize_t n = recv(client, chunk, sizeof(chunk), 0);
#endif
        if (n <= 0) break;
        buffer.append(chunk, static_cast<std::size_t>(n));
        std::size_t newline;
        while ((newline = buffer.find('\n')) != std::string::npos) {
            std::string line = buffer.substr(0, newline);
            buffer.erase(0, newline + 1);
            Telemetry t;
            if (parse_record(line, t)) {
                t.received_at = Clock::now();
                pool.enqueue([t = std::move(t)]() mutable { process_record(std::move(t)); });
            } else {
                invalid.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    close_socket(client);
}

int main(int argc, char** argv) {
    const int port = argc > 1 ? std::atoi(argv[1]) : 9000;
    const std::size_t workers = argc > 2 ? static_cast<std::size_t>(std::max(1, std::atoi(argv[2]))) : std::thread::hardware_concurrency();
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) { std::cerr << "WSAStartup failed\n"; return 1; }
#endif
    log_file.open("telemetry.csv", std::ios::out | std::ios::app);
    if (!log_file) { std::cerr << "Could not open telemetry.csv\n"; return 1; }
    if (log_file.tellp() == 0) log_file << "vehicle,sequence,speed,battery,latitude,longitude,sent_at_ms,queue_latency_us\n";

    socket_t server = socket(AF_INET, SOCK_STREAM, 0);
    if (server == invalid_socket_value) { std::cerr << "Socket creation failed\n"; return 1; }
    int reuse = 1;
#ifdef _WIN32
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#else
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(static_cast<unsigned short>(port));
    if (bind(server, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 || listen(server, 128) < 0) {
        std::cerr << "Bind/listen failed on port " << port << '\n'; close_socket(server); return 1;
    }

    ThreadPool pool(workers);
    std::vector<std::thread> clients;
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::cout << "Telemetry server listening on port " << port << " with " << workers << " workers.\n"
              << "Protocol: vehicle,sequence,speed,battery,latitude,longitude,sent_at_ms (one CSV record per line)\n"
              << "Press Ctrl+C to stop.\n";
    const auto start = Clock::now();
    auto last_report = start;
    while (running) {
        fd_set read_set;
        FD_ZERO(&read_set); FD_SET(server, &read_set);
        timeval timeout{1, 0};
#ifdef _WIN32
        int ready = select(0, &read_set, nullptr, nullptr, &timeout);
#else
        int ready = select(server + 1, &read_set, nullptr, nullptr, &timeout);
#endif
        if (ready > 0 && FD_ISSET(server, &read_set)) {
            socket_t client = accept(server, nullptr, nullptr);
            if (client != invalid_socket_value) {
#ifdef _WIN32
                DWORD timeout_ms = 1000;
                setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
#else
                timeval client_timeout{1, 0};
                setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &client_timeout, sizeof(client_timeout));
#endif
                clients.emplace_back(handle_client, client, std::ref(pool));
            }
        }
        const auto now = Clock::now();
        if (now - last_report >= std::chrono::seconds(5)) {
            const auto elapsed = std::chrono::duration<double>(now - start).count();
            const auto count = processed.load();
            const double throughput = elapsed > 0 ? count / elapsed : 0;
            const auto avg = count ? total_latency_us.load() / static_cast<long long>(count) : 0;
            std::cout << "[METRICS] processed=" << count << " invalid=" << invalid.load()
                      << " throughput=" << std::fixed << std::setprecision(1) << throughput
                      << " msg/s avg_queue_latency=" << avg << " us max_queue_latency=" << max_latency_us.load() << " us\n";
            last_report = now;
        }
    }
    close_socket(server);
    for (auto& client : clients) if (client.joinable()) client.join();
    pool.stop();
    const double elapsed = std::chrono::duration<double>(Clock::now() - start).count();
    const auto count = processed.load();
    std::cout << "\nFinal results\nMessages processed: " << count << "\nInvalid records: " << invalid.load()
              << "\nAverage throughput: " << (elapsed > 0 ? count / elapsed : 0) << " messages/sec"
              << "\nAverage queue latency: " << (count ? total_latency_us.load() / static_cast<long long>(count) : 0) << " us"
              << "\nMaximum queue latency: " << max_latency_us.load() << " us\nLog: telemetry.csv\n";
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}
