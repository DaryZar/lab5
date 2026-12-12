#include "../Common/protocol.h"
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

std::string readLine(const std::string& prompt) {
    std::cout << prompt;
    std::string line;
    std::getline(std::cin, line);
    return line;
}

int readInt(const std::string& prompt, int def) {
    const std::string text = readLine(prompt);
    if (text.empty()) {
        return def;
    }
    try {
        return std::stoi(text);
    } catch (...) {
        return def;
    }
}

double readDouble(const std::string& prompt) {
    try {
        return std::stod(readLine(prompt));
    } catch (...) {
        return 0.0;
    }
}

Message makeRequest(Operation op, int key = 0) {
    Message request;
    request.type = MessageType::Request;
    request.op = op;
    request.record.num = key;
    return request;
}

}

int main() {
    WSADATA data{};
    ::WSAStartup(MAKEWORD(2, 2), &data);
    std::string host = readLine("Server IP/hostname [127.0.0.1]: ");
    if (host.empty()) {
        host = "127.0.0.1";
    }
    const int port = readInt("Server TCP port [5000]: ", 5000);
    const std::string portText = std::to_string(port);
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* resolved = nullptr;
    ::getaddrinfo(host.c_str(), portText.c_str(), &hints, &resolved);
    SOCKET s = INVALID_SOCKET;
    for (addrinfo* item = resolved; item != nullptr; item = item->ai_next) {
        s = ::socket(item->ai_family, item->ai_socktype, item->ai_protocol);
        if (s != INVALID_SOCKET && ::connect(s, item->ai_addr, static_cast<int>(item->ai_addrlen)) == 0) {
            break;
        }
        if (s != INVALID_SOCKET) {
            ::closesocket(s);
            s = INVALID_SOCKET;
        }
    }
    ::freeaddrinfo(resolved);
    if (s == INVALID_SOCKET) {
        std::cerr << "Cannot connect to " << host << ":" << portText << '\n';
        ::WSACleanup();
        return 1;
    }
    std::cout << "Connected.\n";

    auto roundTrip = [&](const Message& request) {
        Message response;
        net::sendMessage(s, request);
        net::recvMessage(s, response);
        return response;
    };

    for (;;) {
        std::cout << "\n1 - read record\n2 - modify record\n3 - list all records\n0 - exit\nChoice: ";
        const int choice = readInt("", 0);
        if (choice == 0) {
            roundTrip(makeRequest(Operation::Quit));
            break;
        }
        if (choice == 3) {
            std::cout << roundTrip(makeRequest(Operation::List)).text;
            continue;
        }
        const Operation operation = (choice == 1) ? Operation::Read : Operation::BeginWrite;
        const int key = readInt("Key (num): ", 0);
        const Message response = roundTrip(makeRequest(operation, key));
        if (response.status != 0) {
            std::cout << "Server: " << response.text << '\n';
            continue;
        }
        std::cout << response.text << '\n';
        std::cout << "Record: " << formatEmployee(response.record) << '\n';
        if (choice == 1) {
            readLine("Press Enter to finish reading... ");
            roundTrip(makeRequest(Operation::Release, key));
            continue;
        }
        Employee changed{};
        changed.num = key;
        const std::string name = readLine("New name (up to 9 bytes): ");
        std::memset(changed.name, 0, sizeof(changed.name));
        const std::size_t copyLen = name.size() < 9 ? name.size() : static_cast<std::size_t>(9);
        std::memcpy(changed.name, name.data(), copyLen);
        changed.hours = readDouble("New hours: ");
        Message commit = makeRequest(Operation::CommitWrite, key);
        commit.record = changed;
        std::cout << roundTrip(commit).text << '\n';
        readLine("Press Enter to finish modification... ");
        roundTrip(makeRequest(Operation::Release, key));
    }
    ::closesocket(s);
    ::WSACleanup();
    return 0;
}
