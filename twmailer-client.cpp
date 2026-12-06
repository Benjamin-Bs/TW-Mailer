#include <iostream>
#include <string>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
#include <arpa/inet.h>

// Prueft lokal, ob der Username max. 8 Zeichen lang ist und nur a-z / 0-9 enthaelt
bool isValidUsername(const std::string& username) {
    if (username.empty() || username.length() > 8) {
        return false;
    }
    for (char c : username) {
        bool isLower = (c >= 'a' && c <= 'z');
        bool isDigit = (c >= '0' && c <= '9');
        if (!isLower && !isDigit) {
            return false;
        }
    }
    return true;
}

// Liest genau eine Zeile vom Server-Socket bis '\n'
bool readLine(int socket, std::string& line) {
    line.clear();
    char ch;
    while (true) {
        ssize_t bytesRead = recv(socket, &ch, 1, 0);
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

std::string loginUser(int socket) {
    std::string username;
    std::string loginMode;
    std::cout << "========================================\n";
    std::cout << " TW-Mailer Anmeldung\n";
    std::cout << "========================================\n";

    while (true) {
        std::cout << "Anmeldung waehlen: [1] LDAP, "
                     "[2] lokaler Test ohne LDAP, [QUIT] Beenden: ";
        if (!std::getline(std::cin, loginMode)) {
            return "";
        }
        if (loginMode == "1" || loginMode == "2") {
            break;
        }
        if (loginMode == "QUIT") {
            sendAll(socket, "QUIT\n");
            return "";
        }
        std::cout << "Ungueltige Auswahl.\n";
    }

    while (true) {
        std::cout << "Benutzername (QUIT zum Beenden): ";
        if (!std::getline(std::cin, username)) {
            return "";
        }
        if (username == "QUIT") {
            sendAll(socket, "QUIT\n");
            return "";
        }

        std::string request;
        if (loginMode == "2") {
            request = "LOGIN_TEST\n" + username + "\n";
        } else {
            char* passwordInput = getpass("LDAP-Passwort: ");
            if (passwordInput == nullptr) {
                return "";
            }
            std::string password(passwordInput);
            std::memset(passwordInput, 0, std::strlen(passwordInput));
            request = "LOGIN\n" + username + "\n" + password + "\n";
            std::fill(password.begin(), password.end(), '\0');
        }

        const bool sent = sendAll(socket, request);
        std::fill(request.begin(), request.end(), '\0');
        if (!sent) {
            std::cout << "Verbindung zum Server verloren.\n";
            return "";
        }

        std::string response;
        if (!readLine(socket, response)) {
            std::cout << "Verbindung zum Server verloren.\n";
            return "";
        }
        if (response == "OK") {
            if (loginMode == "2") {
                std::cout << "Lokaler Testmodus aktiv (nicht per LDAP authentifiziert).\n";
            } else {
                std::cout << "Erfolgreich per LDAP eingeloggt.\n";
            }
            return username;
        }
        if (loginMode == "2") {
            std::cout << "Test-Login abgelehnt. Starte den Server lokal mit "
                         "--allow-local-test-login und verwende einen gueltigen "
                         "Benutzernamen.\n";
        } else {
            std::cout << "Login fehlgeschlagen: Zugangsdaten ungueltig oder LDAP nicht erreichbar.\n";
        }
    }
}

int main(int argc, char* argv[]) {
    if (argc != 3) {
        std::cerr << "Usage: " << argv[0] << " <ip> <port>\n";
        return 1;
    }

    std::string ip = argv[1];
    int port = 0;
    try {
        port = std::stoi(argv[2]);
    } catch (...) {
        std::cerr << "Fehler: Ungueltige Portnummer.\n";
        return 1;
    }

    int clientSocket = socket(AF_INET, SOCK_STREAM, 0);
    if (clientSocket < 0) {
        std::cerr << "Fehler: Socket konnte nicht erstellt werden.\n";
        return 1;
    }

    sockaddr_in serverAddr{};
    serverAddr.sin_family = AF_INET;
    serverAddr.sin_port = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &serverAddr.sin_addr) <= 0) {
        std::cerr << "Fehler: Ungueltige IP-Adresse.\n";
        close(clientSocket);
        return 1;
    }

    if (connect(clientSocket, (struct sockaddr*)&serverAddr, sizeof(serverAddr)) < 0) {
        std::cerr << "Fehler: Verbindung zum Server fehlgeschlagen.\n";
        close(clientSocket);
        return 1;
    }

    std::cout << "Verbunden mit Server (" << ip << ":" << port << ").\n\n";

    const std::string currentUser = loginUser(clientSocket);
    if (currentUser.empty()) {
        close(clientSocket);
        return 0;
    }
    std::cout << "Angemeldet als: " << currentUser << "\n";

    while (true) {
        std::cout << "\nBefehl waehlen (SEND, LIST, READ, DEL, QUIT): ";
        std::string cmd;
        if (!std::getline(std::cin, cmd)) {
            break;
        }

        if (cmd == "SEND") {
            std::string receiver, subject;

            std::cout << "Empfaenger (max. 8 Zeichen, a-z, 0-9): ";
            std::getline(std::cin, receiver);
            if (!isValidUsername(receiver)) {
                std::cout << "Fehler: Ungueltiger Empfaenger.\n";
                continue;
            }

            std::cout << "Betreff (max. 80 Zeichen): ";
            std::getline(std::cin, subject);
            if (subject.length() > 80) {
                std::cout << "Fehler: Betreff darf maximal 80 Zeichen lang sein.\n";
                continue;
            }

            std::cout << "Nachricht (mit '.' in einer eigenen Zeile beenden):\n";
            std::string payload = "SEND\n" + receiver + "\n" + subject + "\n";

            bool bodyComplete = true;
            while (true) {
                std::string line;
                if (!std::getline(std::cin, line)) {
                    bodyComplete = false;
                    break;
                }
                payload += line + "\n";
                if (line == ".") {
                    break;
                }
            }
            if (!bodyComplete) {
                sendAll(clientSocket, "QUIT\n");
                break;
            }

            if (!sendAll(clientSocket, payload)) {
                std::cout << "Verbindung zum Server verloren.\n";
                break;
            }
            std::string response;
            if (!readLine(clientSocket, response)) {
                std::cout << "Verbindung zum Server verloren.\n";
                break;
            }
            std::cout << "Server: " << response << "\n";

        } else if (cmd == "LIST") {
            const std::string request = "LIST\n";
            if (!sendAll(clientSocket, request)) {
                std::cout << "Verbindung zum Server verloren.\n";
                break;
            }

            std::string countStr;
            if (!readLine(clientSocket, countStr)) {
                std::cout << "Verbindung zum Server verloren.\n";
                break;
            }

            int count = 0;
            try {
                count = std::stoi(countStr);
            } catch (const std::exception&) {
                std::cout << "Ungueltige Serverantwort.\n";
                break;
            }
            if (count < 0) {
                std::cout << "Ungueltige Serverantwort.\n";
                break;
            }
            std::cout << "Nachrichten im Postfach (" << count << "):\n";
            bool responseComplete = true;
            for (int i = 1; i <= count; i++) {
                std::string subject;
                if (!readLine(clientSocket, subject)) {
                    responseComplete = false;
                    break;
                }
                std::cout << "  [" << i << "] " << subject << "\n";
            }
            if (!responseComplete) {
                std::cout << "Verbindung zum Server verloren.\n";
                break;
            }

        } else if (cmd == "READ") {
            std::string msgNum;
            std::cout << "Nachrichten-Nummer: ";
            std::getline(std::cin, msgNum);

            std::string request = "READ\n" + msgNum + "\n";
            if (!sendAll(clientSocket, request)) {
                std::cout << "Verbindung zum Server verloren.\n";
                break;
            }

            std::string status;
            if (!readLine(clientSocket, status)) {
                std::cout << "Verbindung zum Server verloren.\n";
                break;
            }
            if (status == "OK") {
                std::string sender, subject;
                if (!readLine(clientSocket, sender) ||
                    !readLine(clientSocket, subject)) {
                    std::cout << "Verbindung zum Server verloren.\n";
                    break;
                }
                std::cout << "--- Nachricht " << msgNum << " ---\n";
                std::cout << "Von:     " << sender << "\n";
                std::cout << "Betreff: " << subject << "\n";
                std::cout << "Inhalt:\n";
                bool messageComplete = false;
                while (true) {
                    std::string line;
                    if (!readLine(clientSocket, line)) {
                        break;
                    }
                    if (line == ".") {
                        messageComplete = true;
                        break;
                    }
                    std::cout << line << "\n";
                }
                if (!messageComplete) {
                    std::cout << "Verbindung zum Server verloren.\n";
                    break;
                }
                std::cout << "---------------------\n";
            } else {
                std::cout << "Server: ERR (Nachricht nicht gefunden)\n";
            }

        } else if (cmd == "DEL") {
            std::string msgNum;
            std::cout << "Nachrichten-Nummer zum Loeschen: ";
            std::getline(std::cin, msgNum);

            std::string request = "DEL\n" + msgNum + "\n";
            if (!sendAll(clientSocket, request)) {
                std::cout << "Verbindung zum Server verloren.\n";
                break;
            }
            std::string response;
            if (!readLine(clientSocket, response)) {
                std::cout << "Verbindung zum Server verloren.\n";
                break;
            }
            std::cout << "Server: " << response << "\n";

        } else if (cmd == "QUIT") {
            std::string request = "QUIT\n";
            sendAll(clientSocket, request);
            std::cout << "Auf Wiedersehen!\n";
            break;

        } else {
            std::cout << "Unbekannter Befehl! Erlaubt: SEND, LIST, READ, DEL, QUIT\n";
        }
    }

    close(clientSocket);
    return 0;
}
