#pragma once
// web_server.h
#define _SILENCE_CXX17_RESULT_OF_DEPRECATION_WARNING
#ifndef WEB_SERVER_H
#define WEB_SERVER_H

#include <string>
#include <functional>
#include <memory>
#include <future>
#include <vector>
#include <queue>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <map>
#include <fstream>
#include <sstream>
#include <iostream>
#include <chrono>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
typedef SOCKET socket_t;
#define CLOSE_SOCKET closesocket
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
typedef int socket_t;
#define INVALID_SOCKET -1
#define SOCKET_ERROR -1
#define CLOSE_SOCKET close
#endif

class ThreadPool {
public:
    ThreadPool(size_t numThreads);
    ~ThreadPool();

    template<typename F, typename... Args>
    auto enqueue(F&& f, Args&&... args) -> std::future<typename std::result_of<F(Args...)>::type>;

private:
    std::vector<std::thread> workers;
    std::queue<std::function<void()>> tasks;
    std::mutex queueMutex;
    std::condition_variable condition;
    std::atomic<bool> stop;
};

template<typename F, typename... Args>
auto ThreadPool::enqueue(F&& f, Args&&... args) -> std::future<typename std::result_of<F(Args...)>::type> {
    using return_type = typename std::result_of<F(Args...)>::type;

    auto task = std::make_shared<std::packaged_task<return_type()>>(
        std::bind(std::forward<F>(f), std::forward<Args>(args)...)
    );

    std::future<return_type> res = task->get_future();

    {
        std::unique_lock<std::mutex> lock(queueMutex);
        if (stop) {
            throw std::runtime_error("enqueue on stopped ThreadPool");
        }
        tasks.emplace([task]() { (*task)(); });
    }

    condition.notify_one();
    return res;
}

struct HttpRequest {
    std::string method;
    std::string path;
    std::string version;
    std::map<std::string, std::string> headers;
    std::string body;
};

struct HttpResponse {
    int statusCode;
    std::string statusMessage;
    std::map<std::string, std::string> headers;
    std::string body;

    HttpResponse() : statusCode(200), statusMessage("OK") {}

    std::string toString() const {
        std::stringstream ss;
        ss << "HTTP/1.1 " << statusCode << " " << statusMessage << "\r\n";
        for (const auto& header : headers) {
            ss << header.first << ": " << header.second << "\r\n";
        }
        ss << "Content-Length: " << body.length() << "\r\n";
        ss << "Connection: close\r\n";
        ss << "\r\n";
        ss << body;
        return ss.str();
    }
};

class WebServer {
public:
    WebServer(int port, size_t threadCount = 4);
    ~WebServer();

    bool start();
    void stop();
    void setStaticDirectory(const std::string& directory);

private:
    int port;
    size_t threadCount;
    std::atomic<bool> running;
    socket_t serverSocket;
    std::unique_ptr<ThreadPool> threadPool;
    std::string staticDirectory;

    void acceptConnections();
    void handleClient(socket_t clientSocket);
    HttpRequest parseRequest(const std::string& request);
    HttpResponse handleRequest(const HttpRequest& request);
    std::string readFile(const std::string& filepath);
    std::string getMimeType(const std::string& path);
    void setupRoutes();
};

#endif



// ThreadPool Implementation
ThreadPool::ThreadPool(size_t numThreads) : stop(false) {
    for (size_t i = 0; i < numThreads; ++i) {
        workers.emplace_back([this] {
            while (true) {
                std::function<void()> task;
                {
                    std::unique_lock<std::mutex> lock(this->queueMutex);
                    this->condition.wait(lock, [this] {
                        return this->stop || !this->tasks.empty();
                        });

                    if (this->stop && this->tasks.empty()) {
                        return;
                    }

                    task = std::move(this->tasks.front());
                    this->tasks.pop();
                }
                task();
            }
            });
    }
}

ThreadPool::~ThreadPool() {
    stop = true;
    condition.notify_all();
    for (std::thread& worker : workers) {
        if (worker.joinable()) {
            worker.join();
        }
    }
}

// WebServer Implementation
WebServer::WebServer(int port, size_t threadCount)
    : port(port), threadCount(threadCount), running(false), serverSocket(INVALID_SOCKET) {

#ifdef _WIN32
    WSADATA wsaData;
    WSAStartup(MAKEWORD(2, 2), &wsaData);
#endif

    staticDirectory = "./www";
}

WebServer::~WebServer() {
    stop();
#ifdef _WIN32
    WSACleanup();
#endif
}

bool WebServer::start() {
    serverSocket = socket(AF_INET, SOCK_STREAM, 0);
    if (serverSocket == INVALID_SOCKET) {
        std::cerr << "Failed to create socket" << std::endl;
        return false;
    }

    int opt = 1;
    if (setsockopt(serverSocket, SOL_SOCKET, SO_REUSEADDR, (char*)&opt, sizeof(opt)) < 0) {
        std::cerr << "Failed to set socket options" << std::endl;
        CLOSE_SOCKET(serverSocket);
        return false;
    }

    struct sockaddr_in serverAddr;
    memset(&serverAddr, 0, sizeof(serverAddr));
    serverAddr.sin_family = AF_INET;
    serverAddr.sin_addr.s_addr = INADDR_ANY;
    serverAddr.sin_port = htons(port);

    if (bind(serverSocket, (struct sockaddr*)&serverAddr, sizeof(serverAddr)) == SOCKET_ERROR) {
        std::cerr << "Failed to bind socket to port " << port << std::endl;
        CLOSE_SOCKET(serverSocket);
        return false;
    }

    if (listen(serverSocket, SOMAXCONN) == SOCKET_ERROR) {
        std::cerr << "Failed to listen on socket" << std::endl;
        CLOSE_SOCKET(serverSocket);
        return false;
    }

    running = true;
    threadPool = std::make_unique<ThreadPool>(threadCount);

    std::cout << "Web server started on port " << port << std::endl;
    std::cout << "Static directory: " << staticDirectory << std::endl;
    std::cout << "Thread pool size: " << threadCount << std::endl;

    // Start accepting connections in a separate thread
    std::thread acceptThread(&WebServer::acceptConnections, this);
    acceptThread.detach();

    return true;
}

void WebServer::stop() {
    running = false;
    if (serverSocket != INVALID_SOCKET) {
        CLOSE_SOCKET(serverSocket);
        serverSocket = INVALID_SOCKET;
    }
}

void WebServer::setStaticDirectory(const std::string& directory) {
    staticDirectory = directory;
}

void WebServer::acceptConnections() {
    while (running) {
        struct sockaddr_in clientAddr;
        socklen_t clientAddrLen = sizeof(clientAddr);

        socket_t clientSocket = accept(serverSocket, (struct sockaddr*)&clientAddr, &clientAddrLen);

        if (clientSocket == INVALID_SOCKET) {
            if (running) {
                std::cerr << "Failed to accept connection" << std::endl;
            }
            continue;
        }

        // Handle client in thread pool
        threadPool->enqueue([this, clientSocket]() {
            handleClient(clientSocket);
            });
    }
}

void WebServer::handleClient(socket_t clientSocket) {
    char buffer[8192];
    std::string request;

    // Receive request
    int bytesReceived = recv(clientSocket, buffer, sizeof(buffer) - 1, 0);
    if (bytesReceived > 0) {
        buffer[bytesReceived] = '\0';
        request = buffer;

        HttpRequest httpRequest = parseRequest(request);
        HttpResponse httpResponse = handleRequest(httpRequest);

        std::string responseStr = httpResponse.toString();
        send(clientSocket, responseStr.c_str(), responseStr.length(), 0);
    }

    CLOSE_SOCKET(clientSocket);
}

HttpRequest WebServer::parseRequest(const std::string& request) {
    HttpRequest result;
    std::stringstream ss(request);
    std::string line;

    // Parse request line
    if (std::getline(ss, line)) {
        std::stringstream lineStream(line);
        lineStream >> result.method >> result.path >> result.version;

        // Clean up path
        if (result.path.empty()) result.path = "/";

        // Remove query string for file serving
        size_t queryPos = result.path.find('?');
        if (queryPos != std::string::npos) {
            result.path = result.path.substr(0, queryPos);
        }
    }

    // Parse headers
    while (std::getline(ss, line) && line != "\r") {
        size_t colonPos = line.find(':');
        if (colonPos != std::string::npos) {
            std::string key = line.substr(0, colonPos);
            std::string value = line.substr(colonPos + 1);

            // Trim whitespace
            value.erase(0, value.find_first_not_of(" \t"));
            value.erase(value.find_last_not_of(" \t\r\n") + 1);

            result.headers[key] = value;
        }
    }

    // Parse body (simplified)
    std::stringstream bodyStream;
    bodyStream << ss.rdbuf();
    result.body = bodyStream.str();

    return result;
}

std::string WebServer::readFile(const std::string& filepath) {
    std::ifstream file(filepath, std::ios::binary);
    if (!file.is_open()) {
        return "";
    }

    std::stringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

std::string WebServer::getMimeType(const std::string& path) {
    if (path.find(".html") != std::string::npos || path.find(".htm") != std::string::npos) {
        return "text/html";
    }
    else if (path.find(".css") != std::string::npos) {
        return "text/css";
    }
    else if (path.find(".js") != std::string::npos) {
        return "application/javascript";
    }
    else if (path.find(".png") != std::string::npos) {
        return "image/png";
    }
    else if (path.find(".jpg") != std::string::npos || path.find(".jpeg") != std::string::npos) {
        return "image/jpeg";
    }
    else if (path.find(".gif") != std::string::npos) {
        return "image/gif";
    }
    else if (path.find(".json") != std::string::npos) {
        return "application/json";
    }
    else if (path.find(".xml") != std::string::npos) {
        return "application/xml";
    }
    else if (path.find(".txt") != std::string::npos) {
        return "text/plain";
    }
    return "application/octet-stream";
}

HttpResponse WebServer::handleRequest(const HttpRequest& request) {
    HttpResponse response;

    std::cout << "[" << std::chrono::system_clock::to_time_t(std::chrono::system_clock::now())
        << "] " << request.method << " " << request.path << std::endl;

    // Route handling
    if (request.path == "/" || request.path == "/index.html") {
        std::string content = readFile(staticDirectory + "/index.html");
        if (content.empty()) {
            response.statusCode = 404;
            response.statusMessage = "Not Found";
            response.body = "<html><body><h1>404 - Index.html not found</h1></body></html>";
        }
        else {
            response.body = content;
        }
    }
    else if (request.path == "/contact" || request.path == "/contact.html") {
        std::string content = readFile(staticDirectory + "/contact.html");
        if (content.empty()) {
            response.statusCode = 404;
            response.statusMessage = "Not Found";
            response.body = "<html><body><h1>404 - Contact page not found</h1></body></html>";
        }
        else {
            response.body = content;
        }
    }
    else if (request.path == "/login" || request.path == "/login.html") {
        std::string content = readFile(staticDirectory + "/login.html");
        if (content.empty()) {
            response.statusCode = 404;
            response.statusMessage = "Not Found";
            response.body = "<html><body><h1>404 - Login page not found</h1></body></html>";
        }
        else {
            response.body = content;
        }
    }
    else if (request.path == "/register" || request.path == "/register.html") {
        std::string content = readFile(staticDirectory + "/register.html");
        if (content.empty()) {
            response.statusCode = 404;
            response.statusMessage = "Not Found";
            response.body = "<html><body><h1>404 - Register page not found</h1></body></html>";
        }
        else {
            response.body = content;
        }
    }
    else if (request.path == "/api/login" && request.method == "POST") {
        // Handle login API
        response.body = R"({"success": true, "message": "Login successful"})";
        response.headers["Content-Type"] = "application/json";
    }
    else if (request.path == "/api/register" && request.method == "POST") {
        // Handle registration API
        response.body = R"({"success": true, "message": "Registration successful"})";
        response.headers["Content-Type"] = "application/json";
    }
    else {
        // Try to serve static file
        std::string filepath = staticDirectory + request.path;
        std::string content = readFile(filepath);

        if (content.empty()) {
            response.statusCode = 404;
            response.statusMessage = "Not Found";
            response.body = "<html><body><h1>404 - Page Not Found</h1>"
                "<p>The requested page was not found on this server.</p>"
                "<p><a href='/'>Go to Home</a></p>"
                "</body></html>";
        }
        else {
            response.body = content;
            response.headers["Content-Type"] = getMimeType(request.path);
        }
    }

    // Add common headers
    response.headers["Server"] = "C++ Web Server";
    response.headers["Cache-Control"] = "no-cache";

    return response;
}

// main.cpp
#include <iostream>
#include <csignal>
#include <atomic>

std::atomic<bool> running(true);

void signalHandler(int signum) {
    std::cout << "\nInterrupt signal (" << signum << ") received. Shutting down..." << std::endl;
    running = false;
}

void createHTMLFiles(const std::string& directory) {
    // Create directory if it doesn't exist
    system(("mkdir -p " + directory).c_str());

    // index.html
    std::ofstream indexFile(directory + "/index.html");
    indexFile << R"(
<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>Home - Web Server</title>
    <style>
        * {
            margin: 0;
            padding: 0;
            box-sizing: border-box;
        }
        body {
            font-family: 'Segoe UI', Tahoma, Geneva, Verdana, sans-serif;
            background: linear-gradient(135deg, #667eea 0%, #764ba2 100%);
            min-height: 100vh;
            padding: 20px;
        }
        .container {
            max-width: 1200px;
            margin: 0 auto;
            background: white;
            border-radius: 20px;
            box-shadow: 0 20px 60px rgba(0,0,0,0.3);
            overflow: hidden;
        }
        nav {
            background: #2c3e50;
            padding: 1rem;
            text-align: center;
        }
        nav a {
            color: white;
            text-decoration: none;
            margin: 0 15px;
            padding: 10px 20px;
            border-radius: 5px;
            transition: background 0.3s;
            display: inline-block;
        }
        nav a:hover {
            background: #34495e;
        }
        .content {
            padding: 40px;
            text-align: center;
        }
        h1 {
            color: #2c3e50;
            margin-bottom: 20px;
            font-size: 2.5em;
        }
        .welcome {
            font-size: 1.2em;
            color: #666;
            margin-bottom: 30px;
            line-height: 1.6;
        }
        .features {
            display: grid;
            grid-template-columns: repeat(auto-fit, minmax(250px, 1fr));
            gap: 20px;
            margin-top: 40px;
        }
        .feature-card {
            background: #f8f9fa;
            padding: 20px;
            border-radius: 10px;
            text-align: center;
        }
        .feature-card h3 {
            color: #667eea;
            margin-bottom: 10px;
        }
        .feature-card p {
            color: #666;
        }
        footer {
            background: #2c3e50;
            color: white;
            text-align: center;
            padding: 20px;
            margin-top: 20px;
        }
        @media (max-width: 768px) {
            .content { padding: 20px; }
            nav a { margin: 5px; }
        }
    </style>
</head>
<body>
    <div class="container">
        <nav>
            <a href="/">Home</a>
            <a href="/contact">Contact</a>
            <a href="/login">Login</a>
            <a href="/register">Register</a>
        </nav>
        <div class="content">
            <h1>Welcome to Our Website</h1>
            <div class="welcome">
                <p>This is a modern, responsive website served by a custom C++ web server with thread pool support.</p>
                <p>The server handles multiple concurrent connections efficiently using a thread pool architecture.</p>
            </div>
            <div class="features">
                <div class="feature-card">
                    <h3>🚀 Fast Performance</h3>
                    <p>Built with C++ for maximum performance and efficiency</p>
                </div>
                <div class="feature-card">
                    <h3>🔄 Thread Pool</h3>
                    <p>Handles multiple concurrent connections seamlessly</p>
                </div>
                <div class="feature-card">
                    <h3>📱 Responsive Design</h3>
                    <p>Looks great on all devices and screen sizes</p>
                </div>
                <div class="feature-card">
                    <h3>🔒 Secure</h3>
                    <p>Implements best practices for web security</p>
                </div>
            </div>
        </div>
        <footer>
            <p>&copy; 2024 C++ Web Server. All rights reserved.</p>
        </footer>
    </div>
</body>
</html>
)";
    indexFile.close();

    // contact.html
    std::ofstream contactFile(directory + "/contact.html");
    contactFile << R"(
<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>Contact Us</title>
    <style>
        * { margin: 0; padding: 0; box-sizing: border-box; }
        body {
            font-family: 'Segoe UI', Tahoma, Geneva, Verdana, sans-serif;
            background: linear-gradient(135deg, #667eea 0%, #764ba2 100%);
            min-height: 100vh;
            padding: 20px;
        }
        .container {
            max-width: 800px;
            margin: 0 auto;
            background: white;
            border-radius: 20px;
            box-shadow: 0 20px 60px rgba(0,0,0,0.3);
            overflow: hidden;
        }
        nav {
            background: #2c3e50;
            padding: 1rem;
            text-align: center;
        }
        nav a {
            color: white;
            text-decoration: none;
            margin: 0 15px;
            padding: 10px 20px;
            border-radius: 5px;
            transition: background 0.3s;
            display: inline-block;
        }
        nav a:hover { background: #34495e; }
        .content {
            padding: 40px;
        }
        h1 {
            color: #2c3e50;
            margin-bottom: 20px;
            text-align: center;
        }
        .contact-info {
            background: #f8f9fa;
            padding: 20px;
            border-radius: 10px;
            margin: 20px 0;
        }
        .contact-info p {
            margin: 10px 0;
            color: #666;
        }
        .contact-form {
            margin-top: 30px;
        }
        .form-group {
            margin-bottom: 20px;
        }
        label {
            display: block;
            margin-bottom: 5px;
            color: #333;
            font-weight: bold;
        }
        input, textarea {
            width: 100%;
            padding: 10px;
            border: 1px solid #ddd;
            border-radius: 5px;
            font-size: 16px;
        }
        button {
            background: #667eea;
            color: white;
            padding: 12px 30px;
            border: none;
            border-radius: 5px;
            cursor: pointer;
            font-size: 16px;
            transition: background 0.3s;
        }
        button:hover {
            background: #5a67d8;
        }
        footer {
            background: #2c3e50;
            color: white;
            text-align: center;
            padding: 20px;
            margin-top: 20px;
        }
    </style>
</head>
<body>
    <div class="container">
        <nav>
            <a href="/">Home</a>
            <a href="/contact">Contact</a>
            <a href="/login">Login</a>
            <a href="/register">Register</a>
        </nav>
        <div class="content">
            <h1>Contact Us</h1>
            <div class="contact-info">
                <p>📧 Email: info@example.com</p>
                <p>📞 Phone: +1 (555) 123-4567</p>
                <p>📍 Address: 123 Web Street, Internet City, 12345</p>
                <p>🕒 Working Hours: Mon-Fri, 9:00 AM - 6:00 PM</p>
            </div>
            <div class="contact-form">
                <h2>Send us a message</h2>
                <form id="contactForm">
                    <div class="form-group">
                        <label for="name">Name:</label>
                        <input type="text" id="name" name="name" required>
                    </div>
                    <div class="form-group">
                        <label for="email">Email:</label>
                        <input type="email" id="email" name="email" required>
                    </div>
                    <div class="form-group">
                        <label for="message">Message:</label>
                        <textarea id="message" name="message" rows="5" required></textarea>
                    </div>
                    <button type="submit">Send Message</button>
                </form>
            </div>
        </div>
        <footer>
            <p>&copy; 2024 C++ Web Server. All rights reserved.</p>
        </footer>
    </div>
    <script>
        document.getElementById('contactForm').addEventListener('submit', function(e) {
            e.preventDefault();
            alert('Message sent successfully! (Demo)');
            this.reset();
        });
    </script>
</body>
</html>
)";
    contactFile.close();

    // login.html
    std::ofstream loginFile(directory + "/login.html");
    loginFile << R"(
<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>Login</title>
    <style>
        * { margin: 0; padding: 0; box-sizing: border-box; }
        body {
            font-family: 'Segoe UI', Tahoma, Geneva, Verdana, sans-serif;
            background: linear-gradient(135deg, #667eea 0%, #764ba2 100%);
            min-height: 100vh;
            padding: 20px;
        }
        .container {
            max-width: 500px;
            margin: 50px auto;
            background: white;
            border-radius: 20px;
            box-shadow: 0 20px 60px rgba(0,0,0,0.3);
            overflow: hidden;
        }
        nav {
            background: #2c3e50;
            padding: 1rem;
            text-align: center;
        }
        nav a {
            color: white;
            text-decoration: none;
            margin: 0 15px;
            padding: 10px 20px;
            border-radius: 5px;
            transition: background 0.3s;
            display: inline-block;
        }
        nav a:hover { background: #34495e; }
        .content {
            padding: 40px;
        }
        h1 {
            color: #2c3e50;
            margin-bottom: 30px;
            text-align: center;
        }
        .form-group {
            margin-bottom: 20px;
        }
        label {
            display: block;
            margin-bottom: 5px;
            color: #333;
            font-weight: bold;
        }
        input {
            width: 100%;
            padding: 10px;
            border: 1px solid #ddd;
            border-radius: 5px;
            font-size: 16px;
        }
        button {
            width: 100%;
            background: #667eea;
            color: white;
            padding: 12px;
            border: none;
            border-radius: 5px;
            cursor: pointer;
            font-size: 16px;
            transition: background 0.3s;
        }
        button:hover {
            background: #5a67d8;
        }
        .register-link {
            text-align: center;
            margin-top: 20px;
            color: #666;
        }
        .register-link a {
            color: #667eea;
            text-decoration: none;
        }
        .register-link a:hover {
            text-decoration: underline;
        }
        footer {
            background: #2c3e50;
            color: white;
            text-align: center;
            padding: 20px;
            margin-top: 20px;
        }
    </style>
</head>
<body>
    <div class="container">
        <nav>
            <a href="/">Home</a>
            <a href="/contact">Contact</a>
            <a href="/login">Login</a>
            <a href="/register">Register</a>
        </nav>
        <div class="content">
            <h1>Login</h1>
            <form id="loginForm">
                <div class="form-group">
                    <label for="username">Username or Email:</label>
                    <input type="text" id="username" name="username" required>
                </div>
                <div class="form-group">
                    <label for="password">Password:</label>
                    <input type="password" id="password" name="password" required>
                </div>
                <button type="submit">Login</button>
            </form>
            <div class="register-link">
                Don't have an account? <a href="/register">Register here</a>
            </div>
        </div>
        <footer>
            <p>&copy; 2024 C++ Web Server. All rights reserved.</p>
        </footer>
    </div>
    <script>
        document.getElementById('loginForm').addEventListener('submit', function(e) {
            e.preventDefault();
            alert('Login functionality would be implemented here (Demo)');
            // Here you would typically send an AJAX request to /api/login
        });
    </script>
</body>
</html>
)";
    loginFile.close();

    // register.html
    std::ofstream registerFile(directory + "/register.html");
    registerFile << R"(
<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>Register</title>
    <style>
        * { margin: 0; padding: 0; box-sizing: border-box; }
        body {
            font-family: 'Segoe UI', Tahoma, Geneva, Verdana, sans-serif;
            background: linear-gradient(135deg, #667eea 0%, #764ba2 100%);
            min-height: 100vh;
            padding: 20px;
        }
        .container {
            max-width: 500px;
            margin: 50px auto;
            background: white;
            border-radius: 20px;
            box-shadow: 0 20px 60px rgba(0,0,0,0.3);
            overflow: hidden;
        }
        nav {
            background: #2c3e50;
            padding: 1rem;
            text-align: center;
        }
        nav a {
            color: white;
            text-decoration: none;
            margin: 0 15px;
            padding: 10px 20px;
            border-radius: 5px;
            transition: background 0.3s;
            display: inline-block;
        }
        nav a:hover { background: #34495e; }
        .content {
            padding: 40px;
        }
        h1 {
            color: #2c3e50;
            margin-bottom: 30px;
            text-align: center;
        }
        .form-group {
            margin-bottom: 20px;
        }
        label {
            display: block;
            margin-bottom: 5px;
            color: #333;
            font-weight: bold;
        }
        input {
            width: 100%;
            padding: 10px;
            border: 1px solid #ddd;
            border-radius: 5px;
            font-size: 16px;
        }
        button {
            width: 100%;
            background: #667eea;
            color: white;
            padding: 12px;
            border: none;
            border-radius: 5px;
            cursor: pointer;
            font-size: 16px;
            transition: background 0.3s;
        }
        button:hover {
            background: #5a67d8;
        }
        .login-link {
            text-align: center;
            margin-top: 20px;
            color: #666;
        }
        .login-link a {
            color: #667eea;
            text-decoration: none;
        }
        .login-link a:hover {
            text-decoration: underline;
        }
        footer {
            background: #2c3e50;
            color: white;
            text-align: center;
            padding: 20px;
            margin-top: 20px;
        }
    </style>
</head>
<body>
    <div class="container">
        <nav>
            <a href="/">Home</a>
            <a href="/contact">Contact</a>
            <a href="/login">Login</a>
            <a href="/register">Register</a>
        </nav>
        <div class="content">
            <h1>Create an Account</h1>
            <form id="registerForm">
                <div class="form-group">
                    <label for="fullname">Full Name:</label>
                    <input type="text" id="fullname" name="fullname" required>
                </div>
                <div class="form-group">
                    <label for="email">Email:</label>
                    <input type="email" id="email" name="email" required>
                </div>
                <div class="form-group">
                    <label for="username">Username:</label>
                    <input type="text" id="username" name="username" required>
                </div>
                <div class="form-group">
                    <label for="password">Password:</label>
                    <input type="password" id="password" name="password" required>
                </div>
                <div class="form-group">
                    <label for="confirm_password">Confirm Password:</label>
                    <input type="password" id="confirm_password" name="confirm_password" required>
                </div>
                <button type="submit">Register</button>
            </form>
            <div class="login-link">
                Already have an account? <a href="/login">Login here</a>
            </div>
        </div>
        <footer>
            <p>&copy; 2024 C++ Web Server. All rights reserved.</p>
        </footer>
    </div>
    <script>
        document.getElementById('registerForm').addEventListener('submit', function(e) {
            e.preventDefault();
            var password = document.getElementById('password').value;
            var confirm = document.getElementById('confirm_password').value;
            
            if (password !== confirm) {
                alert('Passwords do not match!');
                return;
            }
            
            alert('Registration successful! (Demo)');
            // Here you would typically send an AJAX request to /api/register
        });
    </script>
</body>
</html>
)";
    registerFile.close();

    std::cout << "HTML files created in '" << directory << "' directory" << std::endl;
}

int mainserver() {
    signal(SIGINT, signalHandler);

    // Create HTML files
    createHTMLFiles("./www");

    // Create and start web server
    WebServer server(8080, 8); // Port 8080, 8 threads

    if (!server.start()) {
        std::cerr << "Failed to start web server" << std::endl;
        return 1;
    }

    std::cout << "\n========================================" << std::endl;
    std::cout << "Web Server is running!" << std::endl;
    std::cout << "Access the website at: http://localhost:8080" << std::endl;
    std::cout << "Press Ctrl+C to stop the server" << std::endl;
    std::cout << "========================================\n" << std::endl;

    // Keep the server running
    while (running) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    std::cout << "\nShutting down server..." << std::endl;
    server.stop();

    return 0;
}