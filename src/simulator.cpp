#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#include <random>
#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  using socket_t = SOCKET;
  constexpr socket_t invalid_socket_value = INVALID_SOCKET;
  static void close_socket(socket_t s) { closesocket(s); }
#else
  #include <arpa/inet.h>
  #include <sys/socket.h>
  #include <unistd.h>
  using socket_t = int;
  constexpr socket_t invalid_socket_value = -1;
  static void close_socket(socket_t s) { close(s); }
#endif

long long epoch_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

void simulate_vehicle(int id, const std::string& host, int port, int messages, int rate) {
    socket_t sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == invalid_socket_value) { std::cerr << "Vehicle " << id << ": socket failed\n"; return; }
    sockaddr_in server{};
    server.sin_family = AF_INET;
    server.sin_port = htons(static_cast<unsigned short>(port));
    if (inet_pton(AF_INET, host.c_str(), &server.sin_addr) != 1 ||
        connect(sock, reinterpret_cast<sockaddr*>(&server), sizeof(server)) < 0) {
        std::cerr << "Vehicle " << id << ": connection failed\n"; close_socket(sock); return;
    }
    std::mt19937 rng(static_cast<unsigned>(id * 7919 + epoch_ms()));
    std::uniform_real_distribution<double> speed(0.0, 35.0), battery(10.0, 100.0), offset(-0.01, 0.01);
    for (int seq = 1; seq <= messages; ++seq) {
        std::string record = "vehicle_" + std::to_string(id) + "," + std::to_string(seq) + "," +
            std::to_string(speed(rng)) + "," + std::to_string(battery(rng)) + "," +
            std::to_string(13.0827 + offset(rng)) + "," + std::to_string(80.2707 + offset(rng)) + "," +
            std::to_string(epoch_ms()) + "\n";
        const char* data = record.c_str();
        std::size_t remaining = record.size();
        while (remaining > 0) {
#ifdef _WIN32
            int sent = send(sock, data, static_cast<int>(remaining), 0);
#else
            ssize_t sent = send(sock, data, remaining, 0);
#endif
            if (sent <= 0) { remaining = 0; break; }
            data += sent; remaining -= static_cast<std::size_t>(sent);
        }
        if (rate > 0) std::this_thread::sleep_for(std::chrono::microseconds(1000000 / rate));
    }
    close_socket(sock);
}

int main(int argc, char** argv) {
    const int vehicle_count = argc > 1 ? std::max(1, std::atoi(argv[1])) : 10;
    const int messages = argc > 2 ? std::max(1, std::atoi(argv[2])) : 1000;
    const int rate = argc > 3 ? std::max(0, std::atoi(argv[3])) : 0;
    const std::string host = argc > 4 ? argv[4] : "127.0.0.1";
    const int port = argc > 5 ? std::atoi(argv[5]) : 9000;
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) { std::cerr << "WSAStartup failed\n"; return 1; }
#endif
    std::cout << "Simulating " << vehicle_count << " vehicles, " << messages << " messages each.\n";
    const auto start = std::chrono::steady_clock::now();
    std::vector<std::thread> vehicles;
    for (int i = 1; i <= vehicle_count; ++i)
        vehicles.emplace_back(simulate_vehicle, i, std::cref(host), port, messages, rate);
    for (auto& t : vehicles) t.join();
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::cout << "Sent " << static_cast<long long>(vehicle_count) * messages << " records in " << seconds
              << " seconds (" << (seconds > 0 ? vehicle_count * messages / seconds : 0) << " records/sec offered).\n";
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}
