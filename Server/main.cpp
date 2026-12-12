#include "../Common/protocol.h"
#include <atomic>
#include <condition_variable>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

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

class RecordLock {
public:
    void lockRead() {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return !writer_ && waitingWriters_ == 0; });
        ++readers_;
    }

    void unlockRead() {
        std::unique_lock<std::mutex> lock(mutex_);
        --readers_;
        lock.unlock();
        cv_.notify_all();
    }

    void lockWrite() {
        waitingWriters_.fetch_add(1);
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return !writer_ && readers_ == 0; });
        waitingWriters_.fetch_sub(1);
        writer_ = true;
    }

    void unlockWrite() {
        std::unique_lock<std::mutex> lock(mutex_);
        writer_ = false;
        lock.unlock();
        cv_.notify_all();
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    int readers_ = 0;
    std::atomic<int> waitingWriters_{0};
    bool writer_ = false;
};

struct FileStore {
    std::string path;
    std::vector<Employee> records;
    std::vector<std::unique_ptr<RecordLock>> locks;
    mutable std::mutex ioMutex;

    void createFromConsole() {
        path = readLine("Binary file name [employees.dat]: ");
        if (path.empty()) {
            path = "employees.dat";
        }
        const int count = readInt("Number of records: ", 1);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        records.clear();
        locks.clear();
        for (int i = 0; i < count; ++i) {
            std::cout << "Record #" << (i + 1) << ":\n";
            Employee e{};
            e.num = readInt("  num: ", 0);
            const std::string name = readLine("  name (up to 9 bytes): ");
            std::memset(e.name, 0, sizeof(e.name));
            const std::size_t copyLen = name.size() < 9 ? name.size() : static_cast<std::size_t>(9);
            std::memcpy(e.name, name.data(), copyLen);
            e.hours = readDouble("  hours: ");
            out.write(reinterpret_cast<const char*>(&e), static_cast<std::streamsize>(sizeof(e)));
            records.push_back(e);
            locks.push_back(std::make_unique<RecordLock>());
        }
    }

    int find(int num) const {
        std::lock_guard<std::mutex> guard(ioMutex);
        for (std::size_t i = 0; i < records.size(); ++i) {
            if (records[i].num == num) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    void writeRecord(std::size_t index, const Employee& e) {
        std::lock_guard<std::mutex> guard(ioMutex);
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        const std::streamoff offset = static_cast<std::streamoff>(index) * static_cast<std::streamoff>(sizeof(Employee));
        file.seekp(offset, std::ios::beg);
        file.write(reinterpret_cast<const char*>(&e), static_cast<std::streamsize>(sizeof(e)));
        file.flush();
        records[index] = e;
    }

    std::string list() const {
        std::lock_guard<std::mutex> guard(ioMutex);
        std::ostringstream out;
        out << "File '" << path << "', records: " << records.size() << '\n';
        for (const Employee& e : records) {
            out << "  " << formatEmployee(e) << '\n';
        }
        return out.str();
    }

    void print() const {
        std::cout << list();
    }
};

void handleClient(SOCKET clientSocket, FileStore& store) {
    SOCKET s = clientSocket;
    std::size_t heldIndex = 0;
    bool heldWrite = false;
    bool hasLock = false;

    auto reply = [&](const Message& request, std::uint8_t status, const std::string& text, const Employee* record) {
        Message response;
        response.type = MessageType::Response;
        response.op = request.op;
        response.status = status;
        response.text = text;
        if (record != nullptr) {
            response.hasRecord = true;
            response.record = *record;
        }
        net::sendMessage(s, response);
    };

    auto release = [&]() {
        if (!hasLock) {
            return;
        }
        if (heldWrite) {
            store.locks[heldIndex]->unlockWrite();
        } else {
            store.locks[heldIndex]->unlockRead();
        }
        hasLock = false;
        heldWrite = false;
    };

    Message request;
    while (net::recvMessage(s, request)) {
        if (request.op == Operation::List) {
            reply(request, 0, store.list(), nullptr);
            continue;
        }
        if (request.op == Operation::Read || request.op == Operation::BeginWrite) {
            if (hasLock) {
                reply(request, 1, "Finish current record access first", nullptr);
                continue;
            }
            const int index = store.find(request.record.num);
            if (index < 0) {
                reply(request, 1, "No record with such num", nullptr);
                continue;
            }
            heldIndex = static_cast<std::size_t>(index);
            if (request.op == Operation::Read) {
                store.locks[heldIndex]->lockRead();
                heldWrite = false;
                reply(request, 0, "Read access granted", &store.records[heldIndex]);
            } else {
                store.locks[heldIndex]->lockWrite();
                heldWrite = true;
                reply(request, 0, "Write access granted", &store.records[heldIndex]);
            }
            hasLock = true;
            continue;
        }
        if (request.op == Operation::CommitWrite) {
            if (hasLock && heldWrite) {
                store.writeRecord(heldIndex, request.record);
                reply(request, 0, "Changes saved", nullptr);
            } else {
                reply(request, 1, "No active write lock", nullptr);
            }
            continue;
        }
        if (request.op == Operation::Release) {
            release();
            reply(request, 0, "Access released", nullptr);
            continue;
        }
        if (request.op == Operation::Quit) {
            release();
            reply(request, 0, "Session closed", nullptr);
            break;
        }
    }
    release();
    ::closesocket(s);
    std::cout << "Client disconnected.\n";
}
}

int main() {
    WSADATA data{};
    ::WSAStartup(MAKEWORD(2, 2), &data);
    FileStore store;
    store.createFromConsole();
    store.print();
    const int port = readInt("TCP port [5000]: ", 5000);
    const int clientCount = readInt("Number of clients [1]: ", 1);
    SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<u_short>(port));
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    ::bind(listener, reinterpret_cast<sockaddr*>(&address), static_cast<int>(sizeof(address)));
    ::listen(listener, SOMAXCONN);
    std::cout << "Server listening on 0.0.0.0:" << port << ". Expected clients: " << clientCount << '\n';
    std::vector<std::thread> workers;
    for (int i = 0; i < clientCount; ++i) {
        const SOCKET accepted = ::accept(listener, nullptr, nullptr);
        std::cout << "Client #" << (i + 1) << " connected.\n";
        workers.emplace_back(handleClient, accepted, std::ref(store));
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    std::cout << "\nAll clients have finished. Modified file:\n";
    store.print();
    std::cout << "Type 'exit' to stop the server: ";
    std::string command;
    while (std::getline(std::cin, command)) {
        if (command == "exit") {
            break;
        }
        std::cout << "Type 'exit' to stop the server: ";
    }
    ::closesocket(listener);
    ::WSACleanup();
    return 0;
}
