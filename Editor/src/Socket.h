#pragma once
// The few differences between Winsock and POSIX sockets. Include before windows.h.
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include <cstdint>
#include <string>
#include <system_error>

namespace Editor {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket k_invalidSocket = INVALID_SOCKET;
constexpr int k_shutdownSend = SD_SEND, k_shutdownBoth = SD_BOTH;
constexpr int k_sendFlags = 0;
using SocketLength = int;

inline int  SocketError() { return WSAGetLastError(); }
inline bool Interrupted(int) { return false; }
inline int  PollSockets(pollfd* sockets, unsigned count, int timeoutMs) { return WSAPoll(sockets, count, timeoutMs); }
inline void CloseSocket(Socket s) { closesocket(s); }

// A second listener on the port must fail to bind.
inline void SetExclusivePort(Socket s)
{
    const BOOL exclusive = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
}
#else
using Socket = int;
constexpr Socket k_invalidSocket = -1;
constexpr int k_shutdownSend = SHUT_WR, k_shutdownBoth = SHUT_RDWR;
constexpr int k_sendFlags = MSG_NOSIGNAL; // a closed peer is an error, not SIGPIPE
using SocketLength = socklen_t;

inline int  SocketError() { return errno; }
inline bool Interrupted(int error) { return error == EINTR; }
inline int  PollSockets(pollfd* sockets, unsigned count, int timeoutMs) { return poll(sockets, count, timeoutMs); }
inline void CloseSocket(Socket s) { close(s); }

// Two listeners never share a port here; this only allows rebinding while old connections linger in TIME_WAIT.
inline void SetExclusivePort(Socket s)
{
    const int reuse = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
}
#endif

// Repeats a send or recv that a signal interrupted.
template <class Call>
auto RetryInterrupted(Call call)
{
    auto result = call();
    while (result < 0 && Interrupted(SocketError()))
        result = call();
    return result;
}

inline std::string SocketErrorText(const char* what, int code)
{
    return std::string(what) + " failed: " + std::system_category().message(code) + " (" + std::to_string(code) + ")";
}

// Winsock needs process-wide initialization; elsewhere this does nothing.
class SocketLibrary
{
public:
    SocketLibrary()
    {
#ifdef _WIN32
        WSADATA data;
        m_error = WSAStartup(MAKEWORD(2, 2), &data);
#endif
    }
    ~SocketLibrary()
    {
#ifdef _WIN32
        if (m_error == 0)
            WSACleanup();
#endif
    }
    SocketLibrary(const SocketLibrary&) = delete;
    SocketLibrary& operator=(const SocketLibrary&) = delete;
    int Error() const { return m_error; }

private:
    int m_error = 0;
};

} // namespace Editor
