#include <iostream>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include <cstring>
#include <algorithm>
#include <sstream>
#include <unordered_map>

// Price is stored as integer (fixed 4 decimal places)
using Price = int32_t;
using Volume = uint64_t;
using OrderId = uint64_t;
using SequenceNo = uint32_t;

enum class Side : char {
    BID = 'B', //For BUY orders
    ASK = 'S'  //For SELL orders
};

enum class MessageType : char {
    ADD = 'A',
    UPDATE = 'U',
    DELETE = 'D',
    EXECUTE = 'E'
};

struct Order {
    Price price;
    Volume volume;
    Side side;
};

// Price level aggregates orders at the same price
struct PriceLevel {
    Price price;
    Volume totalVolume;
    
    // Constructor
    PriceLevel(Price p = 0, Volume v = 0) : price(p), totalVolume(v) {}
};

// Order book for a single symbol
class OrderBook {
private:
    //std::map<OrderId, Order> orders;
    std::unordered_map<OrderId, Order> orders;
    // Price -> Total Volume at that price
    std::map<Price, Volume, std::greater<Price>> bids; // Descending, highest bid first, reverse ordering
    std::map<Price, Volume> asks; // Ascending, lowest ask first, default ordering
    
public:
    void addOrder(OrderId orderId, Price price, Volume volume, Side side) {
        orders[orderId] = {price, volume, side};
        
        if (side == Side::BID) {
            bids[price] += volume;
        } else {
            asks[price] += volume;
        }
    }
    
    void deleteOrder(OrderId orderId, Side side) {
        auto it = orders.find(orderId);
        if (it == orders.end()) return;
        
        Order& order = it->second;
        
        // CRITICAL FIX: Verify the side matches
        if (order.side != side) {
            std::cerr << "Warning: Side mismatch for order " << orderId 
                    << ". Expected " << static_cast<char>(order.side)
                    << ", got " << static_cast<char>(side) << std::endl;
            return;  // Don't process mismatched side
        }
        
        if (side == Side::BID) {
            bids[order.price] -= order.volume;
            if (bids[order.price] == 0) {
                bids.erase(order.price);
            }
        } else {
            asks[order.price] -= order.volume;
            if (asks[order.price] == 0) {
                asks.erase(order.price);
            }
        }
        
        orders.erase(it);
    }

    void executeOrder(OrderId orderId, Volume tradedQty, Side side) {
        auto it = orders.find(orderId);
        if (it == orders.end()) return;
        
        Order& order = it->second;
        
        // CRITICAL FIX: Verify the side matches
        if (order.side != side) {
            std::cerr << "Warning: Side mismatch for order " << orderId 
                    << ". Expected " << static_cast<char>(order.side)
                    << ", got " << static_cast<char>(side) << std::endl;
            return;  // Don't process mismatched side
        }
        
        if (side == Side::BID) {
            bids[order.price] -= tradedQty;
            if (bids[order.price] == 0) {
                bids.erase(order.price);
            }
        } else {
            asks[order.price] -= tradedQty;
            if (asks[order.price] == 0) {
                asks.erase(order.price);
            }
        }
        
        order.volume -= tradedQty;
        if (order.volume == 0) {
            orders.erase(it);
        }
    }

    void updateOrder(OrderId orderId, Price newPrice, Volume newVolume, Side side) {
        auto it = orders.find(orderId);
        if (it == orders.end()) {
            // Order doesn't exist, treat as add
            addOrder(orderId, newPrice, newVolume, side);
            return;
        }
        
        Order& order = it->second;
        
        // CRITICAL FIX: Verify the side matches
        if (order.side != side) {
            std::cerr << "Warning: Side mismatch for order " << orderId 
                    << ". Expected " << static_cast<char>(order.side)
                    << ", got " << static_cast<char>(side) << std::endl;
            return;  // Don't process mismatched side
        }
        
        Price oldPrice = order.price;
        Volume oldVolume = order.volume;
        
        // Remove old volume from old price
        if (side == Side::BID) {
            bids[oldPrice] -= oldVolume;
            if (bids[oldPrice] == 0) {
                bids.erase(oldPrice);
            }
            bids[newPrice] += newVolume;
        } else {
            asks[oldPrice] -= oldVolume;
            if (asks[oldPrice] == 0) {
                asks.erase(oldPrice);
            }
            asks[newPrice] += newVolume;
        }
        
        order.price = newPrice;
        order.volume = newVolume;
    }
    
    std::vector<PriceLevel> getTopBids(int levels) const {
        // Could be optimized, every message triggers multiple malloc / new calls to resize vector, can cause latency spikes
        std::vector<PriceLevel> result;
        int count = 0;
        for (const auto& [price, volume] : bids) {
            if (count >= levels) break;
            result.push_back({price, volume});
            count++;
        }
        return result;
    }
    
    std::vector<PriceLevel> getTopAsks(int levels) const {
        // Same as above for getTopBids
        std::vector<PriceLevel> result;
        int count = 0;
        for (const auto& [price, volume] : asks) {
            if (count >= levels) break;
            result.push_back({price, volume});
            count++;
        }
        return result;
    }
};

// Snapshot state for detecting changes
struct Snapshot {
    std::vector<PriceLevel> bids; // Top bids
    std::vector<PriceLevel> asks; // Top asks
    
    bool operator==(const Snapshot& other) const {
        return bids == other.bids && asks == other.asks;
    }
    
    bool operator!=(const Snapshot& other) const {
        return !(*this == other);
    }
};

bool operator==(const PriceLevel& a, const PriceLevel& b) {
    return a.price == b.price && a.totalVolume == b.totalVolume;
}

class OrderBookProcessor {
private:
    std::map<std::string, OrderBook> books; // Symbol -> OrderBook
    std::map<std::string, Snapshot> lastSnapshots; // Symbol -> Last Snapshot
    int depthLevels;
    
public:
    OrderBookProcessor(int levels) : depthLevels(levels) {}
    
    void processMessage(SequenceNo seqNo, const std::vector<char>& msgData) {
        if (msgData.empty()) return;
        
        MessageType msgType = static_cast<MessageType>(msgData[0]);
        
        switch (msgType) {
            case MessageType::ADD:
                processAdd(seqNo, msgData);
                break;
            case MessageType::UPDATE:
                processUpdate(seqNo, msgData);
                break;
            case MessageType::DELETE:
                processDelete(seqNo, msgData);
                break;
            case MessageType::EXECUTE:
                processExecute(seqNo, msgData);
                break;
            default:
                // Unknown message type
                std::cerr << "Unknown message type: " << static_cast<char>(msgType) << std::endl;
                break;
        }
    }
    
private:
    void processAdd(SequenceNo seqNo, const std::vector<char>& msg) {
        std::string symbol = readAlpha(msg, 1, 3);
        OrderId orderId = readNumeric<OrderId>(msg, 4);
        Side side = static_cast<Side>(msg[12]);
        Volume size = readNumeric<Volume>(msg, 16);
        Price price = readPrice(msg, 24);
        
        books[symbol].addOrder(orderId, price, size, side);
        checkAndPrintSnapshot(seqNo, symbol);
    }
    
    void processUpdate(SequenceNo seqNo, const std::vector<char>& msg) {
        std::string symbol = readAlpha(msg, 1, 3);
        OrderId orderId = readNumeric<OrderId>(msg, 4);
        Side side = static_cast<Side>(msg[12]);
        Volume size = readNumeric<Volume>(msg, 16);
        Price price = readPrice(msg, 24);
        
        books[symbol].updateOrder(orderId, price, size, side);
        checkAndPrintSnapshot(seqNo, symbol);
    }
    
    void processDelete(SequenceNo seqNo, const std::vector<char>& msg) {
        std::string symbol = readAlpha(msg, 1, 3);
        OrderId orderId = readNumeric<OrderId>(msg, 4);
        Side side = static_cast<Side>(msg[12]);
        
        books[symbol].deleteOrder(orderId, side);
        checkAndPrintSnapshot(seqNo, symbol);
    }
    
    void processExecute(SequenceNo seqNo, const std::vector<char>& msg) {
        std::string symbol = readAlpha(msg, 1, 3);
        OrderId orderId = readNumeric<OrderId>(msg, 4);
        Side side = static_cast<Side>(msg[12]);
        Volume tradedQty = readNumeric<Volume>(msg, 16);
        
        books[symbol].executeOrder(orderId, tradedQty, side);
        checkAndPrintSnapshot(seqNo, symbol);
    }
    
    void checkAndPrintSnapshot(SequenceNo seqNo, const std::string& symbol) {
        Snapshot current;
        current.bids = books[symbol].getTopBids(depthLevels);
        current.asks = books[symbol].getTopAsks(depthLevels);
        
        if (lastSnapshots[symbol] != current) {
            printSnapshot(seqNo, symbol, current);
            lastSnapshots[symbol] = current;
        }
    }
    
    void printSnapshot(SequenceNo seqNo, const std::string& symbol, const Snapshot& snap) {
        std::cout << seqNo << ", " << symbol << ", [";
        
        for (size_t i = 0; i < snap.bids.size(); i++) {
            if (i > 0) std::cout << ", ";
            std::cout << "(" << snap.bids[i].price << ", " << snap.bids[i].totalVolume << ")";
        }
        
        std::cout << "], [";
        
        for (size_t i = 0; i < snap.asks.size(); i++) {
            if (i > 0) std::cout << ", ";
            std::cout << "(" << snap.asks[i].price << ", " << snap.asks[i].totalVolume << ")";
        }
        
        std::cout << "]" << std::endl;
    }
    
    std::string readAlpha(const std::vector<char>& data, size_t offset, size_t len) {
        std::string result(data.begin() + offset, data.begin() + offset + len);
        // Trim trailing spaces
        result.erase(result.find_last_not_of(' ') + 1);
        return result;
    }
    
    template<typename T>
    T readNumeric(const std::vector<char>& data, size_t offset) {
        T value;
        std::memcpy(&value, &data[offset], sizeof(T));
        return value;
    }
    
    Price readPrice(const std::vector<char>& data, size_t offset) {
        Price value;
        std::memcpy(&value, &data[offset], sizeof(Price));
        return value;
    }
};

int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::cerr << "Usage: " << argv[0] << " <depth_levels>" << std::endl;
        return 1;
    }
    
    int depthLevels = std::atoi(argv[1]);
    if (depthLevels <= 0) {
        std::cerr << "Depth levels must be positive" << std::endl;
        return 1;
    }
    
    OrderBookProcessor processor(depthLevels);
    
    // Read from stdin (binary mode)
    std::cin.sync_with_stdio(false);
    
    while (std::cin.good()) {
        // Read header
        SequenceNo seqNo;
        uint32_t msgSize;
        
        std::cin.read(reinterpret_cast<char*>(&seqNo), sizeof(seqNo));
        if (std::cin.gcount() != sizeof(seqNo)) break;
        
        std::cin.read(reinterpret_cast<char*>(&msgSize), sizeof(msgSize));
        if (std::cin.gcount() != sizeof(msgSize)) break;
        
        // Read message data
        std::vector<char> msgData(msgSize);
        std::cin.read(msgData.data(), msgSize);
        if (std::cin.gcount() != static_cast<std::streamsize>(msgSize)) break;
        
        processor.processMessage(seqNo, msgData);
    }
    
    return 0;
}