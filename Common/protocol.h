#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")

struct Employee {
    int num{};
    char name[10]{};
    double hours{};
};

enum class MessageType : std::uint8_t {
    Request = 1,
    Response = 2
};

enum class Operation : std::uint8_t {
    Read = 1,
    BeginWrite = 2,
    CommitWrite = 3,
    Release = 4,
    Quit = 5,
    List = 6
};

struct Message {
    MessageType type = MessageType::Request;
    Operation op = Operation::Read;
    std::uint8_t status = 0;
    bool hasRecord = false;
    Employee record{};
    std::string text;
};

inline std::string formatEmployee(const Employee& e) {
    std::ostringstream out;
    out << "num=" << e.num << ", name='" << e.name << "', hours=" << e.hours;
    return out.str();
}

namespace net {

inline std::string lastErrorString() {
    const DWORD code = ::WSAGetLastError();
    return "WinSock error " + std::to_string(code);
}

inline std::vector<unsigned char> serialize(const Message& m) {
    std::vector<unsigned char> payload;
    payload.push_back(static_cast<unsigned char>(m.type));
    payload.push_back(static_cast<unsigned char>(m.op));
    payload.push_back(m.status);
    payload.push_back(static_cast<unsigned char>(m.hasRecord ? 1 : 0));

    auto appendPod = [&payload](const auto& value) {
        const auto* p = reinterpret_cast<const unsigned char*>(&value);
        payload.insert(payload.end(), p, p + sizeof(value));
    };

    const std::int32_t num = static_cast<std::int32_t>(m.record.num);
    appendPod(num);
    payload.insert(payload.end(), m.record.name, m.record.name + 10);
    appendPod(m.record.hours);

    const std::uint32_t textLength = static_cast<std::uint32_t>(m.text.size());
    appendPod(textLength);
    for (char ch : m.text) {
        payload.push_back(static_cast<unsigned char>(ch));
    }

    const std::uint32_t wireLength = ::htonl(static_cast<std::uint32_t>(payload.size()));
    std::vector<unsigned char> result;
    result.insert(result.end(), reinterpret_cast<const unsigned char*>(&wireLength), reinterpret_cast<const unsigned char*>(&wireLength) + 4);
    result.insert(result.end(), payload.begin(), payload.end());
    return result;
}

inline Message deserialize(const std::vector<unsigned char>& buffer) {
    Message m;
    const unsigned char* p = buffer.data();
    const unsigned char* end = buffer.data() + buffer.size();

    auto readPod = [&p, end](auto& out) {
        if (p + sizeof(out) > end) {
            throw std::runtime_error("Bad payload");
        }
        std::memcpy(&out, p, sizeof(out));
        p += sizeof(out);
    };
    std::uint8_t type = 0;
    std::uint8_t op = 0;
    std::uint8_t status = 0;
    std::uint8_t hasRecord = 0;
    readPod(type);
    readPod(op);
    readPod(status);
    readPod(hasRecord);
    m.type = static_cast<MessageType>(type);
    m.op = static_cast<Operation>(op);
    m.status = status;
    m.hasRecord = hasRecord != 0;
    std::int32_t num = 0;
    readPod(num);
    m.record.num = static_cast<int>(num);
    if (p + 10 > end) {
        throw std::runtime_error("Bad payload");
    }
    std::memset(m.record.name, 0, 10);
    std::memcpy(m.record.name, p, 10);
    p += 10;
    readPod(m.record.hours);
    std::uint32_t textLength = 0;
    readPod(textLength);
    if (p + textLength > end) {
        throw std::runtime_error("Bad payload");
    }
    m.text.assign(reinterpret_cast<const char*>(p), textLength);
    return m;
}

inline bool sendMessage(SOCKET s, const Message& m) {
    const std::vector<unsigned char> data = serialize(m);
    std::size_t sent = 0;
    while (sent < data.size()) {
        const int n = ::send(s, reinterpret_cast<const char*>(data.data() + sent), static_cast<int>(data.size() - sent), 0);
        if (n <= 0) {
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

inline bool recvMessage(SOCKET s, Message& m) {
    unsigned char header[4]{};
    std::size_t received = 0;
    while (received < 4) {
        const int n = ::recv(s, reinterpret_cast<char*>(header) + received, static_cast<int>(4 - received), 0);
        if (n <= 0) {
            return false;
        }
        received += static_cast<std::size_t>(n);
    }

    std::uint32_t wireLength = 0;
    std::memcpy(&wireLength, header, 4);
    const std::size_t payloadLength = ::ntohl(wireLength);
    std::vector<unsigned char> payload(payloadLength);
    received = 0;
    while (received < payload.size()) {
        const int n = ::recv(s, reinterpret_cast<char*>(payload.data() + received), static_cast<int>(payload.size() - received), 0);
        if (n <= 0) {
            return false;
        }
        received += static_cast<std::size_t>(n);
    }

    try {
        m = deserialize(payload);
    } catch (...) {
        return false;
    }
    return true;
}
}
