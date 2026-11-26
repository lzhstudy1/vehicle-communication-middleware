#include "vcm/can_socket.hpp"

#include <linux/can/raw.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <unistd.h>
#include <cstring>
#include <iostream>
#include <fstream>
#include <sstream>

CanSocket::~CanSocket() {
    close();
}

bool CanSocket::open(const std::string& ifname) {
    close();

    sock_ = socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (sock_ < 0) {
        perror("socket");
        return false;
    }

    struct ifreq ifr;
    std::memset(&ifr, 0, sizeof(ifr));
    std::strncpy(ifr.ifr_name, ifname.c_str(), IFNAMSIZ - 1);

    if (ioctl(sock_, SIOCGIFINDEX, &ifr) < 0) {
        perror("ioctl SIOCGIFINDEX");
        close();
        return false;
    }

    struct sockaddr_can addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;

    if (bind(sock_, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close();
        return false;
    }


    return true;
}

void CanSocket::close() {
    if (sock_ >= 0) {
        ::close(sock_);
        sock_ = -1;
    }
}

bool CanSocket::send(const CanFrame& frame) {
    if (sock_ < 0) return false;

    struct can_frame raw = frame.toRaw();
    ssize_t n = write(sock_, &raw, sizeof(raw));
    if (n != sizeof(raw)) {
        perror("write");
        return false;
    }
    return true;
}

#include <poll.h>
#include <errno.h>
#include <unistd.h>

bool CanSocket::receive(CanFrame& frame, int timeout_ms) {
    if (sock_ < 0) return false;

    // 【核心改造1】使用 poll 监控 socket 可读事件，完美支持 0ms 非阻塞
    struct pollfd pfd;
    pfd.fd = sock_;
    pfd.events = POLLIN;

    // 如果传入负数，安全起见当作 0 处理（非阻塞）
    if (timeout_ms < 0) timeout_ms = 0; 

    int ret = poll(&pfd, 1, timeout_ms);
    
    // ret < 0：发生错误
    if (ret < 0) {
        if (errno == EINTR) return false; // 被信号打断，安全退出让上层重试
        return false;
    }
    // ret == 0：超时，没有数据可读
    if (ret == 0) {
        return false; 
    }

    // 【核心改造2】有数据了，设置底层 read 为非阻塞（一次读不到就走）
    struct can_frame raw;
    ssize_t n = read(sock_, &raw, sizeof(raw));
    
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return false; // 极罕见情况：poll 报了可读，但被别人抢走了
        }
        return false;
    }
    
    if (n != sizeof(raw)) {
        return false;
    }

    frame = CanFrame::fromRaw(raw);
    return true;
}

bool CanSocket::setFilter(uint32_t filter_id, uint32_t mask) {
    std::vector<struct can_filter> f = { { filter_id, mask } };
    return setFilters(f);
}

bool CanSocket::setFilters(const std::vector<struct can_filter>& filters) {
    if (sock_ < 0) return false;

    if (filters.empty()) {
        return clearFilter();
    }

    if (setsockopt(sock_, SOL_CAN_RAW, CAN_RAW_FILTER,
                   filters.data(),
                   static_cast<socklen_t>(filters.size() * sizeof(struct can_filter))) < 0) {
        perror("setsockopt CAN_RAW_FILTER");
        return false;
    }
    return true;
}

bool CanSocket::clearFilter() {
    if (sock_ < 0) return false;
    struct can_filter rfilter;
    rfilter.can_id = 0;
    rfilter.can_mask = 0;
    if (setsockopt(sock_, SOL_CAN_RAW, CAN_RAW_FILTER, &rfilter, sizeof(rfilter)) < 0) {
        perror("setsockopt CAN_RAW_FILTER clear");
        return false;
    }
    return true;
}

bool CanSocket::loadFiltersFromFile(const std::string& path) {
    if (sock_ < 0) return false;

    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        std::cerr << "打开过滤器文件失败: " << path << "\n";
        return false;
    }

    std::vector<struct can_filter> filters;
    std::string line;
    int line_no = 0;

    while (std::getline(ifs, line)) {
        ++line_no;

        // 去掉注释部分
        auto pos = line.find('#');
        if (pos != std::string::npos) {
            line = line.substr(0, pos);
        }

        std::istringstream iss(line);
        std::string id_str, mask_str;
        if (!(iss >> id_str)) continue;         // 空行
        if (!(iss >> mask_str)) {
            std::cerr << "第 " << line_no << " 行缺少 mask，跳过\n";
            continue;
        }

        try {
            uint32_t id   = static_cast<uint32_t>(std::stoul(id_str, nullptr, 0));
            uint32_t mask = static_cast<uint32_t>(std::stoul(mask_str, nullptr, 0));

            struct can_filter f;
            f.can_id = id;
            f.can_mask = mask;
            filters.push_back(f);
        } catch (const std::exception& e) {
            std::cerr << "第 " << line_no << " 行解析失败: " << e.what() << "\n";
        }
    }

    if (filters.empty()) {
        std::cerr << "过滤器文件为空: " << path << "\n";
        return false;
    }

    std::cout << "从文件加载了 " << filters.size() << " 条过滤规则\n";
    return setFilters(filters);
}