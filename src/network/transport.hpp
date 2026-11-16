#pragma once

#include "common/types.hpp"

namespace raftkv {

class Transport {
public:
    virtual ~Transport() = default;
    virtual void send_request_vote(NodeId target, const RequestVoteRequest& request) = 0;
    virtual void send_append_entries(NodeId target, const AppendEntriesRequest& request) = 0;
};

} // namespace raftkv
