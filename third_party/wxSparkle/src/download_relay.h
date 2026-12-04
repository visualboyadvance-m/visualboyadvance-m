/*
 *  This file is part of wxSparkle, a wxWidgets port of WinSparkle
 *  (https://winsparkle.org)
 *
 *  Copyright (C) 2009-2026 Vaclav Slavik
 *  SPDX-License-Identifier: MIT (see COPYING)
 */

#ifndef _download_relay_h_
#define _download_relay_h_

#include "http.h"
#include "threads.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>

namespace winsparkle
{
namespace http
{

/**
    Hands a response that arrives on another thread (wxWebRequest's events
    on the main thread, NSURLSession's delegate queue) to the thread that
    called DownloadFile(), which gives it to the sink.

    The worker never waits for the other thread to do anything once it has
    been asked to terminate: it asks for the transfer to be cancelled and
    returns, so a main thread joining it can't deadlock. Share the relay
    (std::shared_ptr) with whatever feeds it, as that may outlive the worker.
 */
class TransferRelay
{
public:
    // --- the side receiving the response; any thread ---

    /// The response's metadata; before any data. Later calls are ignored.
    void SetResponse(const ResponseInfo& info)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if ( m_haveInfo )
            return;
        m_info = info;
        m_haveInfo = true;
        m_cond.notify_all();
    }

    bool HasResponse()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_haveInfo;
    }

    void AddData(const void *data, size_t len)
    {
        if ( !len )
            return;
        std::lock_guard<std::mutex> lock(m_mutex);
        m_chunks.emplace_back(static_cast<const char*>(data), len);
        m_cond.notify_all();
    }

    /// The transfer is done; the response (SetResponse()) says how it went.
    void Finish()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_finished = true;
        m_cond.notify_all();
    }

    /// The transfer failed without a usable response.
    void Fail(const std::string& error)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if ( m_finished )
            return;
        m_finished = true;
        m_failed = true;
        m_error = error;
        m_cond.notify_all();
    }

    // --- the thread that called DownloadFile() ---

    /**
        Gives the response to the request's sink as it arrives, until the
        transfer finishes. Throws on errors, and if the thread is asked to
        terminate; @a cancel (which must not block) is called whenever the
        transfer is abandoned before it finished.
     */
    void Run(const Request& req, const std::function<void()>& cancel)
    {
        bool begun = false;
        for ( ;; )
        {
            ResponseInfo info;
            bool gotInfo = false;
            std::deque<std::string> chunks;
            bool finished = false, failed = false;
            std::string error;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_cond.wait_for(lock, std::chrono::milliseconds(100), [&]
                {
                    return (m_haveInfo && !begun) || !m_chunks.empty() || m_finished;
                });

                if ( req.thread && req.thread->IsTerminationRequested() )
                {
                    lock.unlock();
                    cancel();
                    throw Thread::TerminateThreadException();
                }

                if ( m_haveInfo && !begun )
                {
                    info = m_info;
                    gotInfo = true;
                }
                chunks.swap(m_chunks);
                finished = m_finished;
                failed = m_failed;
                error = m_error;
            }

            if ( failed )
                throw TransferError(req, error);

            try
            {
                if ( gotInfo || (finished && !begun) )
                {
                    if ( !gotInfo )
                        info = ResponseInfo(); // (shouldn't happen)
                    BeginResponse(req, info);
                    begun = true;
                }
                for ( const auto& chunk : chunks )
                    req.sink->Add(chunk.data(), chunk.size());
            }
            catch ( ... )
            {
                if ( !finished )
                    cancel();
                throw;
            }

            if ( finished )
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                EndResponse(req, m_info);
                return;
            }
        }
    }

private:
    std::mutex                  m_mutex;
    std::condition_variable     m_cond;
    bool                        m_haveInfo = false;
    ResponseInfo                m_info;
    std::deque<std::string>     m_chunks;
    bool                        m_finished = false;
    bool                        m_failed = false;
    std::string                 m_error;
};

} // namespace http
} // namespace winsparkle

#endif // _download_relay_h_
