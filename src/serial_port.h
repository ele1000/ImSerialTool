#pragma once

#include <string>
#include <vector>

struct sp_port;

namespace serialtool {

// Serial port settings exposed by the debugging UI.
struct PortConfig {
    int baudrate = 115200;
    int bits = 8;
    int stopbits = 1;
    int parity = 0;      // enum sp_parity
    int flowcontrol = 0; // enum sp_flowcontrol
};

// Thin RAII-ish wrapper around libserialport. The application is
// single-threaded, so no locking is required.
class SerialPort {
public:
    SerialPort();
    ~SerialPort();

    SerialPort(const SerialPort &) = delete;
    SerialPort &operator=(const SerialPort &) = delete;

    bool open(const std::string &name, const PortConfig &config, std::string *error);
    void close();
    bool isOpen() const { return port_ != nullptr; }

    // Apply all settings to an already open port.
    bool applyConfig(const PortConfig &config, std::string *error);

    // Non-blocking read. Returns >0 bytes read, 0 if nothing available,
    // <0 on error.
    int read(unsigned char *buffer, int maxBytes);

    // Blocking write with a short timeout. Returns bytes written or <0.
    int write(const void *data, int size, std::string *error);

    bool setDtr(bool on);
    bool setRts(bool on);

    struct Signals {
        bool cts = false;
        bool dsr = false;
        bool dcd = false;
        bool ri = false;
    };
    Signals signals();

    const std::string &name() const { return name_; }

    static std::vector<std::string> listPorts();

private:
    sp_port *port_ = nullptr;
    std::string name_;
};

} // namespace serialtool
