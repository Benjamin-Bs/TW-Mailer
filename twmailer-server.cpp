#include <arpa/inet.h>
#include <ldap.h>

#include <algorithm>
#include <csignal>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

constexpr const char* LDAP_URI = "ldap://ldap.technikum-wien.at:389";
constexpr const char* LDAP_BASE_DN = "dc=technikum-wien,dc=at";
constexpr int MAX_LOGIN_FAILURES = 3;
constexpr std::time_t BLACKLIST_SECONDS = 60;

int serverSocket = -1;

class FileLock {
public:
    explicit FileLock(const fs::path& path) {
        fd_ = open(path.c_str(), O_CREAT | O_RDWR, 0600);
        if (fd_ == -1) {
            throw std::runtime_error("cannot open lock file " + path.string());
        }
        if (flock(fd_, LOCK_EX) == -1) {
            close(fd_);
            fd_ = -1;
            throw std::runtime_error("cannot lock " + path.string());
        }
    }

    ~FileLock() {
        if (fd_ != -1) {
            flock(fd_, LOCK_UN);
            close(fd_);
        }
    }

    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;

private:
    int fd_ = -1;
};

struct AuthState {
    std::map<std::pair<std::string, std::string>, int> failures;
    std::map<std::string, std::time_t> blacklistedUntil;
};

enum class LdapAuthResult {
    authenticated,
    invalidCredentials,
    unavailable
};

bool isValidUsername(const std::string& username) {
    if (username.empty() || username.length() > 8) {
        return false;
    }
    for (char c : username) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
            return false;
        }
    }
    return true;
}

bool isPositiveNumber(const std::string& value) {
    if (value.empty()) {
        return false;
    }
    for (char c : value) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    try {
        return std::stoull(value) > 0;
    } catch (const std::exception&) {
        return false;
    }
}

bool readLine(int socket, std::string& line) {
    line.clear();
    char ch;
    while (true) {
        const ssize_t bytesRead = recv(socket, &ch, 1, 0);
        if (bytesRead < 0 && errno == EINTR) {
            continue;
        }
        if (bytesRead <= 0) {
            return false;
        }
        if (ch == '\n') {
            return true;
        }
        if (ch != '\r') {
            line += ch;
        }
    }
}

bool sendAll(int socket, const std::string& message) {
    std::size_t sent = 0;
    while (sent < message.length()) {
        const ssize_t bytesSent =
            send(socket, message.data() + sent, message.length() - sent, 0);
        if (bytesSent < 0 && errno == EINTR) {
            continue;
        }
        if (bytesSent <= 0) {
            return false;
        }
        sent += static_cast<std::size_t>(bytesSent);
    }
    return true;
}

AuthState loadAuthState(const fs::path& statePath) {
    AuthState state;
    std::ifstream input(statePath);
    if (!input.is_open()) {
        if (fs::exists(statePath)) {
            throw std::runtime_error("cannot read authentication state");
        }
        return state;
    }

    std::string recordType;
    while (input >> recordType) {
        if (recordType == "A") {
            std::string username;
            std::string ip;
            int failures = 0;
            if (!(input >> std::quoted(username) >> std::quoted(ip) >> failures) ||
                failures < 1 ||
                failures > MAX_LOGIN_FAILURES) {
                throw std::runtime_error("invalid authentication state record");
            }
            state.failures[{username, ip}] = failures;
        } else if (recordType == "B") {
            std::string ip;
            std::time_t expiry = 0;
            if (!(input >> std::quoted(ip) >> expiry) || expiry <= 0) {
                throw std::runtime_error("invalid blacklist state record");
            }
            state.blacklistedUntil[ip] = expiry;
        } else {
            throw std::runtime_error("unknown authentication state record");
        }
    }
    if (input.bad()) {
        throw std::runtime_error("cannot read authentication state");
    }
    return state;
}

void saveAuthState(const fs::path& statePath, const AuthState& state) {
    const fs::path temporaryPath = statePath.string() + ".tmp";
    std::ofstream output(temporaryPath, std::ios::trunc);
    if (!output.is_open()) {
        throw std::runtime_error("cannot write authentication state");
    }
    for (const auto& entry : state.failures) {
        output << "A " << std::quoted(entry.first.first) << ' '
               << std::quoted(entry.first.second) << ' '
               << entry.second << '\n';
    }
    for (const auto& entry : state.blacklistedUntil) {
        output << "B " << std::quoted(entry.first) << ' ' << entry.second << '\n';
    }
    output.close();
    if (!output) {
        throw std::runtime_error("cannot finish writing authentication state");
    }
    fs::rename(temporaryPath, statePath);
}

// Search with a service bind, then verify the user's password with their DN.
LdapAuthResult authenticateWithLdap(const std::string& username,
                                    const std::string& password) {
    if (!isValidUsername(username)) {
        return LdapAuthResult::invalidCredentials;
    }

    const char* serviceDn = std::getenv("TWMAILER_LDAP_SEARCH_DN");
    const char* servicePassword =
        std::getenv("TWMAILER_LDAP_SEARCH_PASSWORD");
    if (serviceDn == nullptr || serviceDn[0] == '\0' ||
        servicePassword == nullptr || servicePassword[0] == '\0') {
        std::cerr << "LDAP service bind is not configured. Set "
                     "TWMAILER_LDAP_SEARCH_DN and "
                     "TWMAILER_LDAP_SEARCH_PASSWORD.\n";
        return LdapAuthResult::unavailable;
    }

    LDAP* ldap = nullptr;
    const int initializeResult = ldap_initialize(&ldap, LDAP_URI);
    if (initializeResult != LDAP_SUCCESS || ldap == nullptr) {
        std::cerr << "LDAP initialization failed: "
                  << ldap_err2string(initializeResult) << '\n';
        if (ldap != nullptr) {
            ldap_unbind_ext_s(ldap, nullptr, nullptr);
        }
        return LdapAuthResult::unavailable;
    }

    int version = LDAP_VERSION3;
    int optionResult =
        ldap_set_option(ldap, LDAP_OPT_PROTOCOL_VERSION, &version);
    if (optionResult == LDAP_SUCCESS) {
        optionResult = ldap_set_option(ldap, LDAP_OPT_REFERRALS, LDAP_OPT_OFF);
    }
    timeval timeout{};
    timeout.tv_sec = 5;
    if (optionResult == LDAP_SUCCESS) {
        optionResult = ldap_set_option(ldap, LDAP_OPT_NETWORK_TIMEOUT, &timeout);
    }
    if (optionResult != LDAP_SUCCESS) {
        std::cerr << "LDAP option setup failed: "
                  << ldap_err2string(optionResult) << '\n';
        ldap_unbind_ext_s(ldap, nullptr, nullptr);
        return LdapAuthResult::unavailable;
    }

    berval serviceCredentials{};
    serviceCredentials.bv_val = const_cast<char*>(servicePassword);
    serviceCredentials.bv_len = std::strlen(servicePassword);
    int bindResult = ldap_sasl_bind_s(
        ldap, serviceDn, LDAP_SASL_SIMPLE, &serviceCredentials, nullptr, nullptr,
        nullptr);
    if (bindResult != LDAP_SUCCESS) {
        std::cerr << "LDAP service bind failed: "
                  << ldap_err2string(bindResult) << '\n';
        ldap_unbind_ext_s(ldap, nullptr, nullptr);
        return LdapAuthResult::unavailable;
    }

    const std::string filter = "(uid=" + username + ")";
    char* attributes[] = {const_cast<char*>("uid"), nullptr};
    LDAPMessage* results = nullptr;
    const int searchResult = ldap_search_ext_s(
        ldap, LDAP_BASE_DN, LDAP_SCOPE_SUBTREE, filter.c_str(), attributes, 0,
        nullptr, nullptr, &timeout, 2, &results);
    if (searchResult != LDAP_SUCCESS) {
        std::cerr << "LDAP user search failed: "
                  << ldap_err2string(searchResult) << '\n';
        if (results != nullptr) {
            ldap_msgfree(results);
        }
        ldap_unbind_ext_s(ldap, nullptr, nullptr);
        return LdapAuthResult::unavailable;
    }

    const int entryCount = ldap_count_entries(ldap, results);
    if (entryCount != 1) {
        if (results != nullptr) {
            ldap_msgfree(results);
        }
        ldap_unbind_ext_s(ldap, nullptr, nullptr);
        if (entryCount == 0) {
            return LdapAuthResult::invalidCredentials;
        }
        std::cerr << "LDAP user search returned multiple matching entries.\n";
        return LdapAuthResult::unavailable;
    }

    LDAPMessage* entry = ldap_first_entry(ldap, results);
    char* userDn = entry == nullptr ? nullptr : ldap_get_dn(ldap, entry);
    if (userDn == nullptr) {
        std::cerr << "LDAP user search returned an entry without a DN.\n";
        ldap_msgfree(results);
        ldap_unbind_ext_s(ldap, nullptr, nullptr);
        return LdapAuthResult::unavailable;
    }

    berval credentials{};
    credentials.bv_val = const_cast<char*>(password.c_str());
    credentials.bv_len = password.length();
    bindResult = ldap_sasl_bind_s(ldap, userDn, LDAP_SASL_SIMPLE, &credentials,
                                  nullptr, nullptr, nullptr);
    ldap_memfree(userDn);
    ldap_msgfree(results);
    ldap_unbind_ext_s(ldap, nullptr, nullptr);

    if (bindResult == LDAP_SUCCESS) {
        return LdapAuthResult::authenticated;
    }
    if (bindResult != LDAP_INVALID_CREDENTIALS &&
        bindResult != LDAP_NO_SUCH_OBJECT) {
        std::cerr << "LDAP bind failed: " << ldap_err2string(bindResult) << '\n';
    }
    if (bindResult == LDAP_INVALID_CREDENTIALS ||
        bindResult == LDAP_NO_SUCH_OBJECT) {
        return LdapAuthResult::invalidCredentials;
    }
    return LdapAuthResult::unavailable;
}

bool handleLogin(int clientSocket, const std::string& username,
                 const std::string& password, const std::string& ip,
                 const fs::path& spoolDir, bool& loginAccepted) {
    loginAccepted = false;
    const fs::path statePath = spoolDir / ".twmailer-auth-state";
    // Keep the read-check-authenticate-update sequence atomic across processes.
    FileLock lock(spoolDir / ".twmailer-auth.lock");
    AuthState state = loadAuthState(statePath);
    const std::time_t now = std::time(nullptr);

    const auto blacklist = state.blacklistedUntil.find(ip);
    if (blacklist != state.blacklistedUntil.end()) {
        if (blacklist->second > now) {
            return sendAll(clientSocket, "ERR\n");
        }
        state.blacklistedUntil.erase(blacklist);
        for (auto it = state.failures.begin(); it != state.failures.end();) {
            if (it->first.second == ip) {
                it = state.failures.erase(it);
            } else {
                ++it;
            }
        }
        saveAuthState(statePath, state);
    }

    const auto key = std::make_pair(username, ip);
    const auto failureCount = state.failures.find(key);
    if (failureCount != state.failures.end() &&
        failureCount->second >= MAX_LOGIN_FAILURES) {
        state.blacklistedUntil[ip] = now + BLACKLIST_SECONDS;
        saveAuthState(statePath, state);
        return sendAll(clientSocket, "ERR\n");
    }

    const LdapAuthResult authResult = authenticateWithLdap(username, password);
    loginAccepted = authResult == LdapAuthResult::authenticated;
    if (authResult == LdapAuthResult::authenticated) {
        state.failures.erase(key);
    } else if (authResult == LdapAuthResult::invalidCredentials) {
        int& failures = state.failures[key];
        ++failures;
        if (failures >= MAX_LOGIN_FAILURES) {
            state.blacklistedUntil[ip] = now + BLACKLIST_SECONDS;
        }
    }
    saveAuthState(statePath, state);
    return sendAll(clientSocket, loginAccepted ? "OK\n" : "ERR\n");
}

bool handleLocalTestLogin(int clientSocket, const std::string& username,
                          const std::string& ip, bool enabled,
                          bool& loginAccepted) {
    loginAccepted = false;
    if (!enabled || ip != "127.0.0.1" || !isValidUsername(username)) {
        return sendAll(clientSocket, "ERR\n");
    }

    loginAccepted = true;
    return sendAll(clientSocket, "OK\n");
}

int countMessages(const fs::path& userDir) {
    int count = 0;
    while (fs::exists(userDir / (std::to_string(count + 1) + ".txt"))) {
        ++count;
    }
    return count;
}

bool handleSend(int clientSocket, const std::string& sender,
                const std::string& spoolDir) {
    std::string receiver;
    std::string subject;
    if (!readLine(clientSocket, receiver) || !readLine(clientSocket, subject)) {
        return false;
    }

    // Read dynamically sized lines; the protocol places no limit on body size.
    std::string body;
    std::string line;
    while (readLine(clientSocket, line)) {
        if (line == ".") {
            break;
        }
        body += line + '\n';
    }
    if (line != ".") {
        return false;
    }
    if (!isValidUsername(receiver) || subject.length() > 80) {
        return sendAll(clientSocket, "ERR\n");
    }

    try {
        const fs::path spoolPath(spoolDir);
        // Protect numbering and file creation as one cross-process operation.
        FileLock lock(spoolPath / ".twmailer-mail.lock");
        const fs::path userDir = spoolPath / receiver;
        fs::create_directories(userDir);
        const fs::path filePath =
            userDir / (std::to_string(countMessages(userDir) + 1) + ".txt");
        std::ofstream output(filePath, std::ios::binary);
        if (!output.is_open()) {
            std::cerr << "SEND failed: cannot create " << filePath << '\n';
            return sendAll(clientSocket, "ERR\n");
        }
        output << sender << '\n' << subject << '\n' << body;
        output.close();
        if (!output) {
            return sendAll(clientSocket, "ERR\n");
        }
        return sendAll(clientSocket, "OK\n");
    } catch (const std::exception& error) {
        std::cerr << "SEND failed: " << error.what() << '\n';
        return sendAll(clientSocket, "ERR\n");
    }
}

bool handleList(int clientSocket, const std::string& username,
                const std::string& spoolDir) {
    try {
        const fs::path spoolPath(spoolDir);
        // Keep reads consistent with concurrent sends and deletes.
        FileLock lock(spoolPath / ".twmailer-mail.lock");
        const fs::path userDir = spoolPath / username;
        std::vector<std::string> subjects;
        if (fs::exists(userDir) && fs::is_directory(userDir)) {
            const int total = countMessages(userDir);
            for (int i = 1; i <= total; ++i) {
                std::ifstream input(userDir / (std::to_string(i) + ".txt"));
                std::string sender;
                std::string subject;
                if (!input.is_open() || !std::getline(input, sender) ||
                    !std::getline(input, subject)) {
                    throw std::runtime_error("cannot read message " +
                                             std::to_string(i));
                }
                subjects.push_back(subject);
            }
        }

        std::string response = std::to_string(subjects.size()) + '\n';
        for (const std::string& subject : subjects) {
            response += subject + '\n';
        }
        return sendAll(clientSocket, response);
    } catch (const std::exception& error) {
        std::cerr << "LIST failed: " << error.what() << '\n';
        return false;
    }
}

bool handleRead(int clientSocket, const std::string& username,
                const std::string& messageNumber, const std::string& spoolDir) {
    if (!isPositiveNumber(messageNumber)) {
        return sendAll(clientSocket, "ERR\n");
    }

    std::string content;
    try {
        const fs::path spoolPath(spoolDir);
        // Keep the selected message stable until its complete contents are read.
        FileLock lock(spoolPath / ".twmailer-mail.lock");
        const fs::path messagePath =
            spoolPath / username / (messageNumber + ".txt");
        std::ifstream input(messagePath, std::ios::binary);
        if (!input.is_open()) {
            return sendAll(clientSocket, "ERR\n");
        }
        content.assign(std::istreambuf_iterator<char>(input),
                       std::istreambuf_iterator<char>());
        if (input.bad()) {
            throw std::runtime_error("cannot read message file");
        }
        if (content.empty() || content.back() != '\n') {
            content += '\n';
        }
    } catch (const std::exception& error) {
        std::cerr << "READ failed: " << error.what() << '\n';
        return sendAll(clientSocket, "ERR\n");
    }
    return sendAll(clientSocket, "OK\n" + content + ".\n");
}

bool handleDelete(int clientSocket, const std::string& username,
                  const std::string& messageNumber, const std::string& spoolDir) {
    if (!isPositiveNumber(messageNumber)) {
        return sendAll(clientSocket, "ERR\n");
    }

    try {
        const fs::path spoolPath(spoolDir);
        // Deletion and subsequent renumbering must not interleave with other mail operations.
        FileLock lock(spoolPath / ".twmailer-mail.lock");
        const fs::path userDir = spoolPath / username;
        const int messageToDelete = std::stoi(messageNumber);
        const int total = countMessages(userDir);
        if (messageToDelete > total) {
            return sendAll(clientSocket, "ERR\n");
        }

        if (!fs::remove(userDir / (messageNumber + ".txt"))) {
            return sendAll(clientSocket, "ERR\n");
        }
        for (int i = messageToDelete + 1; i <= total; ++i) {
            fs::rename(userDir / (std::to_string(i) + ".txt"),
                       userDir / (std::to_string(i - 1) + ".txt"));
        }
        return sendAll(clientSocket, "OK\n");
    } catch (const std::exception& error) {
        std::cerr << "DEL failed: " << error.what() << '\n';
        return sendAll(clientSocket, "ERR\n");
    }
}

void handleClient(int clientSocket, const std::string& ip,
                  const std::string& spoolDir, bool allowLocalTestLogin) {
    // Authentication and username are connection-local session state.
    bool authenticated = false;
    std::string username;
    std::string command;
    while (readLine(clientSocket, command)) {
        if (command == "QUIT") {
            return;
        }
        if (command == "LOGIN_TEST" && !authenticated) {
            std::string loginName;
            if (!readLine(clientSocket, loginName)) {
                return;
            }
            bool loginAccepted = false;
            if (!handleLocalTestLogin(clientSocket, loginName, ip,
                                      allowLocalTestLogin, loginAccepted)) {
                return;
            }
            if (loginAccepted) {
                username = loginName;
                authenticated = true;
            }
            continue;
        }
        if (command == "LOGIN" && !authenticated) {
            std::string loginName;
            std::string password;
            if (!readLine(clientSocket, loginName) ||
                !readLine(clientSocket, password)) {
                return;
            }
            try {
                bool loginAccepted = false;
                const bool responseSent =
                    handleLogin(clientSocket, loginName, password, ip, spoolDir,
                                loginAccepted);
                std::fill(password.begin(), password.end(), '\0');
                if (!responseSent) {
                    return;
                }
                if (loginAccepted) {
                    username = loginName;
                    authenticated = true;
                }
            } catch (const std::exception& error) {
                std::fill(password.begin(), password.end(), '\0');
                std::cerr << "LOGIN failed: " << error.what() << '\n';
                if (!sendAll(clientSocket, "ERR\n")) {
                    return;
                }
            }
            continue;
        }
        if (!authenticated) {
            if (!sendAll(clientSocket, "ERR\n")) {
                return;
            }
            continue;
        }

        if (command == "SEND") {
            if (!handleSend(clientSocket, username, spoolDir)) {
                return;
            }
        } else if (command == "LIST") {
            if (!handleList(clientSocket, username, spoolDir)) {
                return;
            }
        } else if (command == "READ" || command == "DEL") {
            std::string messageNumber;
            if (!readLine(clientSocket, messageNumber)) {
                return;
            }
            const bool responseSent =
                command == "READ"
                    ? handleRead(clientSocket, username, messageNumber, spoolDir)
                    : handleDelete(clientSocket, username, messageNumber, spoolDir);
            if (!responseSent) {
                return;
            }
        } else if (!sendAll(clientSocket, "ERR\n")) {
            return;
        }
    }
}

void handleSignal(int) {
    if (serverSocket != -1) {
        close(serverSocket);
    }
    _exit(0);
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc != 3 && argc != 4) {
        std::cerr << "Usage: " << argv[0]
                  << " <port> <mail-spool-directory> "
                     "[--allow-local-test-login]\n";
        return 1;
    }

    bool allowLocalTestLogin = false;
    if (argc == 4) {
        if (std::string(argv[3]) != "--allow-local-test-login") {
            std::cerr << "Error: unknown server option.\n";
            return 1;
        }
        allowLocalTestLogin = true;
    }

    int port = 0;
    try {
        port = std::stoi(argv[1]);
    } catch (const std::exception&) {
        std::cerr << "Error: invalid port number.\n";
        return 1;
    }
    if (port < 1 || port > 65535) {
        std::cerr << "Error: port must be between 1 and 65535.\n";
        return 1;
    }

    const std::string spoolDir = argv[2];
    try {
        fs::create_directories(spoolDir);
    } catch (const std::exception& error) {
        std::cerr << "Cannot create mail spool: " << error.what() << '\n';
        return 1;
    }

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
    std::signal(SIGCHLD, SIG_IGN);
    std::signal(SIGPIPE, SIG_IGN);

    serverSocket = socket(AF_INET, SOCK_STREAM, 0);
    if (serverSocket < 0) {
        std::cerr << "Error: could not create socket.\n";
        return 1;
    }

    int reuseAddress = 1;
    if (setsockopt(serverSocket, SOL_SOCKET, SO_REUSEADDR, &reuseAddress,
                   sizeof(reuseAddress)) < 0) {
        std::cerr << "Warning: could not enable SO_REUSEADDR.\n";
    }

    sockaddr_in serverAddress{};
    serverAddress.sin_family = AF_INET;
    serverAddress.sin_addr.s_addr = INADDR_ANY;
    serverAddress.sin_port = htons(static_cast<uint16_t>(port));
    if (bind(serverSocket, reinterpret_cast<sockaddr*>(&serverAddress),
             sizeof(serverAddress)) < 0) {
        std::cerr << "Error: bind failed on port " << port << ".\n";
        close(serverSocket);
        return 1;
    }
    if (listen(serverSocket, 20) < 0) {
        std::cerr << "Error: listen failed.\n";
        close(serverSocket);
        return 1;
    }

    std::cout << "TW-Mailer server listening on port " << port << "...\n";
    if (allowLocalTestLogin) {
        std::cout << "Local no-LDAP test login enabled for loopback clients only.\n";
    }
    while (true) {
        sockaddr_in clientAddress{};
        socklen_t addressLength = sizeof(clientAddress);
        const int clientSocket = accept(
            serverSocket, reinterpret_cast<sockaddr*>(&clientAddress),
            &addressLength);
        if (clientSocket < 0) {
            if (errno == EINTR) {
                continue;
            }
            std::cerr << "Error: accept failed.\n";
            continue;
        }

        char clientIp[INET_ADDRSTRLEN] = {};
        if (inet_ntop(AF_INET, &clientAddress.sin_addr, clientIp,
                      sizeof(clientIp)) == nullptr) {
            close(clientSocket);
            continue;
        }

        const pid_t child = fork();
        if (child == 0) {
            close(serverSocket);
            handleClient(clientSocket, clientIp, spoolDir, allowLocalTestLogin);
            close(clientSocket);
            _exit(0);
        }
        // The parent only accepts connections; the child owns the client socket.
        close(clientSocket);
        if (child < 0) {
            std::cerr << "Error: could not fork client process.\n";
        }
    }
}
