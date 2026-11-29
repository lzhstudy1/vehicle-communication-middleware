#pragma once

#include <cstdint>
#include <string>

struct CanFrame;

struct CanFilter{
    uint32_t id = 0;
    uint32_t mask = 0;
};

class ICanDriver{
    public:
        virtual ~ICanDriver() = default;
        
        virtual bool open(const std::string &ifname) = 0;
        
        virtual void close() = 0;
        
        virtual bool send(const CanFrame &frame) = 0;
        
        virtual bool receive(CanFrame &frame, int timeout_ms) = 0;
        
        virtual bool setFilter(const CanFilter &filter) = 0;
};