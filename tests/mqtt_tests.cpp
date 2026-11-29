#include "mqtt_grid_publisher.hpp"

#include <mosquitto.h>

#include <arpa/inet.h>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <pty.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace
{
using namespace std::chrono_literals;

void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

int free_port()
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    check(fd >= 0, "test socket");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    check(bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "test bind");
    socklen_t size = sizeof(address);
    check(getsockname(fd, reinterpret_cast<sockaddr*>(&address), &size) == 0, "test getsockname");
    close(fd);
    return ntohs(address.sin_port);
}

class Broker
{
public:
    Broker(std::string executable, std::string config)
        : executable_(std::move(executable)), config_(std::move(config)) {}
    ~Broker() { stop(); }
    void start()
    {
        pid_ = fork();
        check(pid_ >= 0, "broker fork");
        if (pid_ == 0)
        {
            execl(executable_.c_str(), executable_.c_str(), "-c", config_.c_str(), nullptr);
            _exit(127);
        }
    }
    void stop()
    {
        if (pid_ <= 0) return;
        int status = 0;
        if (waitpid(pid_, &status, WNOHANG) == 0)
        {
            kill(pid_, SIGTERM);
            waitpid(pid_, &status, 0);
        }
        pid_ = -1;
    }
private:
    std::string executable_;
    std::string config_;
    pid_t pid_ = -1;
};

struct Received
{
    std::vector<std::string> state;
    std::vector<std::string> status;
};

void on_message(mosquitto*, void* context, const mosquitto_message* message)
{
    auto& received = *static_cast<Received*>(context);
    const std::string payload(static_cast<const char*>(message->payload), message->payloadlen);
    if (std::string(message->topic) == "test/grid/state") received.state.push_back(payload);
    if (std::string(message->topic) == "test/grid/status") received.status.push_back(payload);
}

mosquitto* subscribe(int port, Received& received)
{
    mosquitto* client = mosquitto_new(nullptr, true, &received);
    check(client != nullptr, "subscriber create");
    mosquitto_message_callback_set(client, on_message);
    check(mosquitto_username_pw_set(client, "powerlog", "test-only") == MOSQ_ERR_SUCCESS,
          "subscriber credentials");
    int result = MOSQ_ERR_UNKNOWN;
    for (int i = 0; i < 50; ++i)
    {
        result = mosquitto_connect(client, "127.0.0.1", port, 10);
        if (result == MOSQ_ERR_SUCCESS) break;
        std::this_thread::sleep_for(100ms);
    }
    check(result == MOSQ_ERR_SUCCESS, "subscriber connect");
    check(mosquitto_subscribe(client, nullptr, "test/grid/#", 0) == MOSQ_ERR_SUCCESS, "subscribe");
    for (int i = 0; i < 4; ++i) check(mosquitto_loop(client, 100, 1) == MOSQ_ERR_SUCCESS, "subscriber loop");
    return client;
}

bool wait_for(mosquitto* client, const std::function<bool()>& condition, int milliseconds)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (condition()) return true;
        if (mosquitto_loop(client, 100, 1) != MOSQ_ERR_SUCCESS) return false;
    }
    return condition();
}

bool contains(const std::vector<std::string>& values, const std::string& part)
{
    for (const auto& value : values)
        if (value.find(part) != std::string::npos) return true;
    return false;
}

GridReading reading()
{
    GridReading value;
    for (auto& phase : value.phases)
    {
        phase.consumption_kw = 1.0;
        phase.injection_kw = 0.0;
    }
    return value;
}

void process_p1_with_broker_down(MqttGridPublisher& publisher, const std::string& root)
{
    int master = -1;
    int slave = -1;
    char device[256]{};
    check(openpty(&master, &slave, device, nullptr, nullptr) == 0, "offline P1 openpty");
    const std::string logs = root + "/logs";
    {
        P1Logger logger(device, logs);
        logger.set_grid_reading_callback([&](const GridReading& value) { publisher.submit(value); });
        logger.run();
        const std::string body =
            "/test\r\n"
            "1-0:21.7.0(01.000*kW)\r\n1-0:22.7.0(00.000*kW)\r\n"
            "1-0:41.7.0(01.000*kW)\r\n1-0:42.7.0(00.000*kW)\r\n"
            "1-0:61.7.0(01.000*kW)\r\n1-0:62.7.0(00.000*kW)\r\n!";
        std::uint16_t crc = 0;
        for (unsigned char byte : body)
        {
            crc ^= byte;
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
        }
        std::ostringstream stream;
        stream << body << std::uppercase << std::hex << std::setfill('0') << std::setw(4) << crc << "\r\n";
        const std::string telegram = stream.str();
        check(write(master, telegram.data(), telegram.size()) == static_cast<ssize_t>(telegram.size()),
              "offline P1 write");
        logger.run();
        check(logger.latest_phase_power()[0].consumption_kw == 1.0, "P1 stopped during broker outage");
        bool csv_has_reading = false;
        for (const auto& entry : std::filesystem::directory_iterator(logs))
        {
            if (entry.path().extension() != ".csv") continue;
            std::ifstream csv(entry.path());
            std::string header;
            std::string row;
            csv_has_reading = static_cast<bool>(std::getline(csv, header) && std::getline(csv, row));
            if (csv_has_reading) break;
        }
        check(csv_has_reading, "CSV stopped during broker outage");
    }
    close(master);
    close(slave);
}
}

int main(int argc, char** argv)
{
    char directory[] = "/tmp/powerlog-mqtt-test-XXXXXX";
    if (argc != 4 || !mkdtemp(directory)) return 1;
    const std::string root = directory;
    try
    {
        const int port = free_port();
        const std::string config_path = root + "/broker.conf";
        const std::string password_path = root + "/password";
        const std::string broker_password_path = root + "/broker-passwords";
        const pid_t passwd_process = fork();
        check(passwd_process >= 0, "password fork");
        if (passwd_process == 0)
        {
            execl(argv[2], argv[2], "-b", "-c", broker_password_path.c_str(), "powerlog", "test-only", nullptr);
            _exit(127);
        }
        int passwd_status = 0;
        check(waitpid(passwd_process, &passwd_status, 0) == passwd_process &&
              WIFEXITED(passwd_status) && WEXITSTATUS(passwd_status) == 0, "create broker password");
        {
            std::ofstream config(config_path);
            config << "listener " << port << " 127.0.0.1\nallow_anonymous false\npassword_file "
                   << broker_password_path << "\npersistence false\n";
            std::ofstream password(password_path);
            password << "test-only\n";
        }
        chmod(password_path.c_str(), 0600);
        Broker broker(argv[1], config_path);
        broker.start();
        MqttConfig config;
        config.enabled = true;
        config.port = port;
        config.password_file = password_path;
        config.base_topic = "test/grid";
        config.client_id = "powerlog-test";
        config.stale_timeout_ms = 2500;
        config.publish_interval_ms = 100;
        config.qos = std::stoi(argv[3]);
        Received received;
        mosquitto* subscriber = nullptr;
        {
            MqttGridPublisher publisher(config);
            subscriber = subscribe(port, received);
            publisher.submit(reading());
            check(wait_for(subscriber, [&] { return contains(received.state, "\"sequence\":1"); }, 5000),
                  "first state / sequence");
            publisher.submit(reading());
            check(wait_for(subscriber, [&] { return contains(received.state, "\"sequence\":2"); }, 5000),
                  "second state / sequence");
            check(wait_for(subscriber, [&] { return contains(received.status, "\"valid_p1\":true"); }, 5000),
                  "valid status");
            received.status.clear();
            check(wait_for(subscriber, [&] { return contains(received.status, "\"valid_p1\":false"); }, 5000),
                  "stale status");
            const auto sent = received.state.size();
            wait_for(subscriber, [] { return false; }, 500);
            check(received.state.size() == sent, "stale state replayed");
            publisher.submit(reading());
            check(wait_for(subscriber, [&] { return contains(received.state, "\"sequence\":3"); }, 5000),
                  "recovery");
            broker.stop();
            mosquitto_destroy(subscriber);
            process_p1_with_broker_down(publisher, root);
            std::this_thread::sleep_for(3000ms);
            broker.start();
            received = {};
            subscriber = subscribe(port, received);
            std::this_thread::sleep_for(2200ms);
            publisher.submit(reading());
            check(wait_for(subscriber, [&] { return contains(received.state, "\"sequence\":5"); }, 8000),
                  "reconnect latest state");
            check(!contains(received.state, "\"sequence\":4"), "stale disconnected state replayed");
            mosquitto_destroy(subscriber);
        }
        check(mosquitto_lib_init() == MOSQ_ERR_SUCCESS, "subscriber library init");
        received = {};
        subscriber = subscribe(port, received);
        check(wait_for(subscriber, [&] { return contains(received.status, "\"online\":false"); }, 5000),
              "retained offline last will");
        wait_for(subscriber, [] { return false; }, 500);
        check(received.state.empty(), "state must not be retained");
        mosquitto_destroy(subscriber);
        mosquitto_lib_cleanup();
        broker.stop();
        std::filesystem::remove_all(root);
        std::cout << "MQTT-integratietests geslaagd\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << "MQTT-test mislukt: " << error.what() << '\n';
        std::filesystem::remove_all(root);
        return 1;
    }
}
