/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The endpoint's result frame writer, shared by its source files
// (endpoint.cpp, endpoint_radio.cpp). Private to the endpoint.

#pragma once

#include <algorithm>

#include "endpoint.hpp"

namespace ale_station
{

// One result frame, written at the end of the output buffer.
class Endpoint::Result
{
public:
    Result(Endpoint& endpoint, const Request& request, const std::uint64_t session) noexcept
        : mEndpoint{endpoint}, mStart{endpoint.mTxUsed}, mHeader{ale1::Kind::result, request.header.operation, 0, session, request.header.id, endpoint.mIdentity.boot},
          mWriter{endpoint.mTx.subspan(std::min(endpoint.mTx.size(), mStart + ale1::header_bytes))}
    {
    }

    ale1::Writer& out() noexcept { return mWriter; }

    void finish() noexcept
    {
        if (!mWriter.ok() || mEndpoint.mTx.size() < mStart + ale1::header_bytes)
        {
            mEndpoint.mIdentity.log("pc link: result for operation %04x too large; not sent\r\n", mHeader.operation);
            return;
        }

        mHeader.payload_bytes = static_cast<std::uint32_t>(mWriter.size());
        ale1::encode_header(mHeader, mEndpoint.mTx.subspan(mStart).first<ale1::header_bytes>());
        mEndpoint.mTxUsed = mStart + ale1::header_bytes + mWriter.size();
    }

private:
    Endpoint& mEndpoint;
    std::size_t mStart;
    ale1::Header mHeader;
    ale1::Writer mWriter;
};

} // namespace ale_station
