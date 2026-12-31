#include "serial_port.h"

extern "C" {
#include "libserialport.h"
}

#include <cstring>

namespace serialtool {
namespace {

std::string errorString(enum sp_return ret)
{
    if (ret == SP_ERR_FAIL) {
        char *message = sp_last_error_message();
        std::string result = message ? message : "system error";
        if (message)
            sp_free_error_message(message);
        return result;
    }
    switch (ret) {
    case SP_ERR_ARG:
        return "invalid argument";
    case SP_ERR_MEM:
        return "out of memory";
    case SP_ERR_SUPP:
        return "operation not supported";
    default:
        return "unknown error";
    }
}

void setError(std::string *error, const std::string &message)
{
    if (error)
        *error = message;
}

} // namespace

SerialPort::SerialPort() = default;

SerialPort::~SerialPort()
{
    close();
}

bool SerialPort::open(const std::string &name, const PortConfig &config,
                      std::string *error)
{
    close();

    sp_port *port = nullptr;
    enum sp_return ret = sp_get_port_by_name(name.c_str(), &port);
    if (ret != SP_OK) {
        setError(error, "sp_get_port_by_name: " + errorString(ret));
        return false;
    }

    ret = sp_open(port, SP_MODE_READ_WRITE);
    if (ret != SP_OK) {
        setError(error, "sp_open: " + errorString(ret));
        sp_free_port(port);
        return false;
    }

    port_ = port;
    name_ = name;
    if (!applyConfig(config, error)) {
        close();
        return false;
    }
    return true;
}

void SerialPort::close()
{
    if (port_) {
        sp_close(port_);
        sp_free_port(port_);
        port_ = nullptr;
    }
    name_.clear();
}

bool SerialPort::applyConfig(const PortConfig &config, std::string *error)
{
    if (!port_) {
        setError(error, "port is not open");
        return false;
    }

    struct sp_port_config *cfg = nullptr;
    enum sp_return ret = sp_new_config(&cfg);
    if (ret != SP_OK) {
        setError(error, "sp_new_config: " + errorString(ret));
        return false;
    }

    bool ok = true;
    if (sp_set_config_baudrate(cfg, config.baudrate) != SP_OK
        || sp_set_config_bits(cfg, config.bits) != SP_OK
        || sp_set_config_parity(cfg, static_cast<enum sp_parity>(config.parity)) != SP_OK
        || sp_set_config_stopbits(cfg, config.stopbits) != SP_OK
        || sp_set_config_flowcontrol(cfg, static_cast<enum sp_flowcontrol>(config.flowcontrol)) != SP_OK) {
        setError(error, "invalid serial configuration");
        ok = false;
    } else {
        ret = sp_set_config(port_, cfg);
        if (ret != SP_OK) {
            setError(error, "sp_set_config: " + errorString(ret));
            ok = false;
        }
    }

    sp_free_config(cfg);
    return ok;
}

int SerialPort::read(unsigned char *buffer, int maxBytes)
{
    if (!port_)
        return 0;
    const enum sp_return ret = sp_nonblocking_read(port_, buffer, static_cast<size_t>(maxBytes));
    if (ret == SP_ERR_FAIL && sp_last_error_code() == 0)
        return 0; // nothing pending, not a real failure
    return static_cast<int>(ret);
}

int SerialPort::write(const void *data, int size, std::string *error)
{
    if (!port_) {
        setError(error, "port is not open");
        return -1;
    }
    const enum sp_return ret = sp_blocking_write(port_, data, static_cast<size_t>(size), 200);
    if (ret < 0) {
        setError(error, "sp_blocking_write: " + errorString(ret));
        return static_cast<int>(ret);
    }
    return static_cast<int>(ret);
}

bool SerialPort::setDtr(bool on)
{
    if (!port_)
        return false;
    return sp_set_dtr(port_, on ? SP_DTR_ON : SP_DTR_OFF) == SP_OK;
}

bool SerialPort::setRts(bool on)
{
    if (!port_)
        return false;
    return sp_set_rts(port_, on ? SP_RTS_ON : SP_RTS_OFF) == SP_OK;
}

SerialPort::Signals SerialPort::signals()
{
    Signals result;
    if (!port_)
        return result;

    enum sp_signal signal = static_cast<enum sp_signal>(0);
    if (sp_get_signals(port_, &signal) != SP_OK)
        return result;

    result.cts = (signal & SP_SIG_CTS) != 0;
    result.dsr = (signal & SP_SIG_DSR) != 0;
    result.dcd = (signal & SP_SIG_DCD) != 0;
    result.ri = (signal & SP_SIG_RI) != 0;
    return result;
}

std::vector<std::string> SerialPort::listPorts()
{
    std::vector<std::string> result;

    struct sp_port **ports = nullptr;
    if (sp_list_ports(&ports) != SP_OK)
        return result;

    for (struct sp_port **it = ports; it && *it; ++it) {
        const char *name = sp_get_port_name(*it);
        if (name)
            result.emplace_back(name);
    }

    sp_free_port_list(ports);
    return result;
}

} // namespace serialtool
