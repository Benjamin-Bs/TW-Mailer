#include <iostream>
#include <string>
#include <vector>
#include <sstream>
#include <fstream>
#include <filesystem>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>

namespace fs = std::filesystem;

// Hilfsfunktion: Liest eine Zeile vom Socket (gepuffert über \n)
std::string readLine(int clientSocket) {
    std::string line = "";
    char buffer;
    while (true) {
        ssize_t bytesRead = recv(clientSocket, &buffer, 1, 0);
        if (bytesRead <= 0) {
            return ""; // Verbindung geschlossen oder Fehler
        }
        if (buffer == '\n') {
            break;
        }
        if (buffer != '\r') { // Ignoriere Carriage Return (\r)
            line += buffer;
        }
    }
    return line;
}

// Hilfsfunktion: Antwortet dem Client
void sendResponse(int clientSocket, const std::string& message) {
    send(clientSocket, message.c_str(), message.length(), 0);
}

// SEND Behandlung
void handleSend(int clientSocket, const std::string& mailSpoolDir) {
    std::string sender = readLine(clientSocket);
    std::string receiver = readLine(clientSocket);
    std::string subject = readLine(clientSocket);

    std::string messageBody = "";
    while (true) {
        std::string line = readLine(clientSocket);
        if (line == ".") {
            break; // Ende der Nachricht gemäß Protokoll
        }
        messageBody += line + "\n";
    }

    // Pfad für den Empfänger-Ordner erstellen
    fs::path userDir = fs::path(mailSpoolDir) / receiver;
    try {
        fs::create_directories(userDir);

        // Dateiname anhand von Durchnummerierung bestimmen
        int fileCount = 1;
        for (const auto& entry : fs::directory_iterator(userDir)) {
            if (entry.is_regular_file()) {
                fileCount++;
            }
        }

        fs::path filePath = userDir / (std::to_string(fileCount) + ".txt");
        std::ofstream outFile(filePath);
        if (!outFile.is_open()) {
            sendResponse(clientSocket, "ERR\n");
            return;
        }

        outFile << sender << "\n";
        outFile << subject << "\n";
        outFile << messageBody;
        outFile.close();

        sendResponse(clientSocket, "OK\n");
    } catch (...) {
        sendResponse(clientSocket, "ERR\n");
    }
}

// LIST Behandlung
void handleList(int clientSocket, const std::string& mailSpoolDir) {
    std::string username = readLine(clientSocket);
    fs::path userDir = fs::path(mailSpoolDir) / username;

    if (!fs::exists(userDir) || !fs::is_directory(userDir)) {
        sendResponse(clientSocket, "0\n");
        return;
    }

    std::vector<std::string> subjects;
    int index = 1;
    while (true) {
        fs::path filePath = userDir / (std::to_string(index) + ".txt");
        if (!fs::exists(filePath)) {
            break;
        }
        std::ifstream inFile(filePath);
        if (inFile.is_open()) {
            std::string sender, subject;
            std::getline(inFile, sender);
            std::getline(inFile, subject);
            subjects.push_back(subject);
            inFile.close();
        }
        index++;
    }

    std::string response = std::to_string(subjects.size()) + "\n";
    for (const auto& sub : subjects) {
        response += sub + "\n";
    }
    sendResponse(clientSocket, response);
}

// READ Behandlung
void handleRead(int clientSocket, const std::string& mailSpoolDir) {
    std::string username = readLine(clientSocket);
    std::string msgNumStr = readLine(clientSocket);

    fs::path filePath = fs::path(mailSpoolDir) / username / (msgNumStr + ".txt");

    if (!fs::exists(filePath)) {
        sendResponse(clientSocket, "ERR\n");
        return;
    }

    std::ifstream inFile(filePath);
    if (!inFile.is_open()) {
        sendResponse(clientSocket, "ERR\n");
        return;
    }

    std::string sender, subject, bodyLine;
    std::getline(inFile, sender);
    std::getline(inFile, subject);

    std::string fullMessage = "Sender: " + sender + "\nSubject: " + subject + "\nContent:\n";
    while (std::getline(inFile, bodyLine)) {
        fullMessage += bodyLine + "\n";
    }
    inFile.close();

    sendResponse(clientSocket, "OK\n" + fullMessage);
}

// DEL Behandlung
void handleDel(int clientSocket, const std::string& mailSpoolDir) {
    std::string username = readLine(clientSocket);
    std::string msgNumStr = readLine(clientSocket);

    fs::path filePath = fs::path(mailSpoolDir) / username / (msgNumStr + ".txt");

    if (fs::exists(filePath) && fs::remove(filePath)) {
        sendResponse(clientSocket, "OK\n");
    } else {
        sendResponse(clientSocket, "ERR\n");
    }
}

int main(int argc, char* argv[]) {
    if (argc != 3) {
        std::cerr << "Usage: " << argv[0] << " <port> <mail-spool-directoryname>\n";
        return 1;
    }

    int port = std::stoi(argv[1]);
    std::string mailSpoolDir = argv[2];

    // Spool-Ordner beim Starten anlegen, falls er nicht existiert
    fs::create_directories(mailSpoolDir);

    int serverSocket = socket(AF_INET, SOCK_STREAM, 0);
    if (serverSocket == -1) {
        std::cerr << "Fehler beim Erstellen des Sockets.\n";
        return 1;
    }

    int opt = 1;
    setsockopt(serverSocket, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in serverAddr{};
    serverAddr.sin_family = AF_INET;
    serverAddr.sin_addr.s_addr = INADDR_ANY;
    serverAddr.sin_port = htons(port);

    if (bind(serverSocket, (struct sockaddr*)&serverAddr, sizeof(serverAddr)) < 0) {
        std::cerr << "Bind fehlgeschlagen.\n";
        close(serverSocket);
        return 1;
    }

    if (listen(serverSocket, 5) < 0) {
        std::cerr << "Listen fehlgeschlagen.\n";
        close(serverSocket);
        return 1;
    }

    std::cout << "TW-Mailer Server gestartet auf Port " << port << "...\n";

    // Iterativer Server (verarbeitet eine Verbindung nach der anderen)
    while (true) {
        sockaddr_in clientAddr{};
        socklen_t addrLen = sizeof(clientAddr);
        int clientSocket = accept(serverSocket, (struct sockaddr*)&clientAddr, &addrLen);

        if (clientSocket < 0) {
            continue;
        }

        std::cout << "Client verbunden.\n";

        bool clientConnected = true;
        while (clientConnected) {
            std::string command = readLine(clientSocket);
            if (command.empty()) {
                break;
            }

            if (command == "SEND") {
                handleSend(clientSocket, mailSpoolDir);
            } else if (command == "LIST") {
                handleList(clientSocket, mailSpoolDir);
            } else if (command == "READ") {
                handleRead(clientSocket, mailSpoolDir);
            } else if (command == "DEL") {
                handleDel(clientSocket, mailSpoolDir);
            } else if (command == "QUIT") {
                clientConnected = false;
            } else {
                sendResponse(clientSocket, "ERR\n");
            }
        }

        close(clientSocket);
        std::cout << "Client verbindung getrennt.\n";
    }

    close(serverSocket);
    return 0;
}
