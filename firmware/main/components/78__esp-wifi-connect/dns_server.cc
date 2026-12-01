#include "dns_server.h"
#include <esp_log.h>
#include <lwip/sockets.h>
#include <lwip/netdb.h>

#define TAG "DnsServer"

DnsServer::DnsServer() {
}

DnsServer::~DnsServer() {
    Stop();
}

void DnsServer::Start(esp_ip4_addr_t gateway) {
    // If already running, stop first
    if (running_) {
        Stop();
    }

    ESP_LOGI(TAG, "Starting DNS server");
    gateway_ = gateway;

    fd_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd_ < 0) {
        ESP_LOGE(TAG, "Failed to create socket");
        return;
    }

    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = gateway.addr;
    server_addr.sin_port = htons(port_);

    if (bind(fd_, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        ESP_LOGE(TAG, "failed to bind port %d", port_);
        close(fd_);
        fd_ = -1;
        return;
    }

    // Keep the socket owned by the worker until recvfrom has returned.
    // The timeout also bounds shutdown on lwIP ports without UDP shutdown.
    timeval timeout{1, 0};
    if (setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
        !(stopped_ = xSemaphoreCreateBinary())) {
        close(fd_);
        fd_ = -1;
        return;
    }
    running_ = true;
    if (xTaskCreate([](void* arg) {
        auto* server = static_cast<DnsServer*>(arg);
        server->Run();
        xSemaphoreGive(server->stopped_);
        vTaskDelete(nullptr);
    }, "DnsServerTask", 4096, this, 5, nullptr) != pdPASS) {
        running_ = false;
        close(fd_);
        fd_ = -1;
        vSemaphoreDelete(stopped_);
        stopped_ = nullptr;
    }
}

void DnsServer::Stop() {
    if (!running_.exchange(false)) return;
    shutdown(fd_, SHUT_RD);
    xSemaphoreTake(stopped_, portMAX_DELAY);
    close(fd_);
    fd_ = -1;
    vSemaphoreDelete(stopped_);
    stopped_ = nullptr;
}

void DnsServer::Run() {
    char buffer[512];
    while (running_) {
        struct sockaddr_in client_addr;
        socklen_t client_addr_len = sizeof(client_addr);
        int len = recvfrom(fd_, buffer, sizeof(buffer), 0, (struct sockaddr *)&client_addr, &client_addr_len);
        if (len < 0) {
            if (!running_) {
                // Socket was closed during Stop(), exit gracefully
                break;
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK)
                ESP_LOGE(TAG, "recvfrom failed, errno=%d", errno);
            continue;
        }

        if (!running_) {
            break;
        }
        // The answer below appends 16 bytes to the query in place. Any client
        // of the setup hotspot could otherwise send a full-size datagram
        // and have those bytes written past the end of this stack buffer.
        if (len < 12 || len > static_cast<int>(sizeof(buffer)) - 16) {
            continue;
        }

        // Simple DNS response: point all queries to 192.168.4.1
        buffer[2] |= 0x80;  // Set response flag
        buffer[3] |= 0x80;  // Set Recursion Available
        buffer[7] = 1;      // Set answer count to 1

        // Add answer section
        memcpy(&buffer[len], "\xc0\x0c", 2);  // Name pointer
        len += 2;
        memcpy(&buffer[len], "\x00\x01\x00\x01\x00\x00\x00\x1c\x00\x04", 10);  // Type, class, TTL, data length
        len += 10;
        memcpy(&buffer[len], &gateway_.addr, 4);  // 192.168.4.1
        len += 4;
        ESP_LOGI(TAG, "Sending DNS response to %s", inet_ntoa(gateway_.addr));

        sendto(fd_, buffer, len, 0, (struct sockaddr *)&client_addr, client_addr_len);
    }

    ESP_LOGI(TAG, "DNS server task exiting");
}
