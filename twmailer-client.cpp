#include <iostream>
#include <string>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
#include <arpa/inet.h>

std::string readResponse(int socket) {
    char buffer[1024];
    memset(buffer, 0, sizeof(buffer));
    ssize_t bytesRead = recv(socket, buffer, sizeof(buffer) - 1, 0);
    if (bytesRead > 0) {
        return std::string(buffer);
    }
    return "";
}

int main(int argc, char* argv[]) {
    if (argc != 3) {
        std::cerr << "Usage: " << argv[0] << " <ip> <port>\n";
        return 1;
    }

    std::string ip = argv[1];
    int port = std::stoi(argv[2]);

    int clientSocket = socket(AF_INET, SOCK_STREAM, 0);
    if (clientSocket < 0) {
        std::cerr << "Socket konnte nicht erstellt werden.\n";
        return 1;
    }

    sockaddr_in serverAddr{};
    serverAddr.sin_family = AF_INET;
    serverAddr.sin_port = htons(port);
    inet_pton(AF_INET, ip.c_str(), &serverAddr.sin_addr);

    if (connect(clientSocket, (struct sockaddr*)&serverAddr, sizeof(serverAddr)) < 0) {
        std::cerr << "Verbindung zum Server fehlgeschlagen.\n";
        close(clientSocket);
        return 1;
    }

    std::cout << "Erfolgreich mit Server verbunden!\n";

    // --- Simple Login ohne Validierung ---
    std::string currentUser = "";
    while (currentUser.empty()) {
        std::cout << "========================================\n";
        std::cout << " Please enter your Username to log in: ";
        std::getline(std::cin, currentUser);
        if (currentUser.empty()) {
            std::cout << " Username cannot be empty. Try again.\n";
        }
    }
    std::cout << " Logged in as: " << currentUser << "\n";
    std::cout << "========================================\n";

    while (true) {
        std::cout << "\nChoose Command (SEND, LIST, READ, DEL, QUIT): ";
        std::string cmd;
        if (!(std::cin >> cmd)) break;
        std::cin.ignore();

        if (cmd == "SEND") {
            std::string receiver, subject, line;
            std::cout << "Receiver: ";
            std::getline(std::cin, receiver);
            std::cout << "Subject: ";
            std::getline(std::cin, subject);
            std::cout << "Message (end with '.' on a new line):\n";

            // Nutzt automatisch den eingeloggten Benutzer als Sender
            std::string messagePayload = "SEND\n" + currentUser + "\n" + receiver + "\n" + subject + "\n";
            while (true) {
                std::getline(std::cin, line);
                messagePayload += line + "\n";
                if (line == ".") break;
            }

            send(clientSocket, messagePayload.c_str(), messagePayload.length(), 0);
            std::cout << "Server Response:\n" << readResponse(clientSocket);

        } else if (cmd == "LIST") {
            // Fragt das Postfach des eingeloggten Benutzers ab
            std::string request = "LIST\n" + currentUser + "\n";
            send(clientSocket, request.c_str(), request.length(), 0);
            std::cout << "Server Response:\n" << readResponse(clientSocket);

        } else if (cmd == "READ") {
            std::string msgNum;
            std::cout << "Message Number: ";
            std::cin >> msgNum;
            std::cin.ignore();

            std::string request = "READ\n" + currentUser + "\n" + msgNum + "\n";
            send(clientSocket, request.c_str(), request.length(), 0);
            std::cout << "Server Response:\n" << readResponse(clientSocket);

        } else if (cmd == "DEL") {
            std::string msgNum;
            std::cout << "Message Number: ";
            std::cin >> msgNum;
            std::cin.ignore();

            std::string request = "DEL\n" + currentUser + "\n" + msgNum + "\n";
            send(clientSocket, request.c_str(), request.length(), 0);
            std::cout << "Server Response:\n" << readResponse(clientSocket);

        } else if (cmd == "QUIT") {
            std::string request = "QUIT\n";
            send(clientSocket, request.c_str(), request.length(), 0);
            break;
        } else {
            std::cout << "Unbekannter Befehl!\n";
        }
    }

    close(clientSocket);
    return 0;
}
