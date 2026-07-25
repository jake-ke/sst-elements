// Copyright 2009-2025 NTESS. Under the terms
// of Contract DE-NA0003525 with NTESS, the U.S.
// Government retains certain rights in this software.
//
// Copyright (c) 2009-2025, NTESS
// All rights reserved.
//
// Portions are copyright of other developers:
// See the file CONTRIBUTORS.TXT in the top level directory
// of the distribution for more information.
//
// This file is part of the SST software package. For license
// information, see the LICENSE file in the top level directory of the
// distribution.


#include <sst_config.h>
#include <vector>
#include "coherencemgr/Incoherent.h"

using namespace SST;
using namespace SST::MemHierarchy;

/* Debug macros included from util.h */

/*----------------------------------------------------------------------------------------------------------------------
 * Incoherent Controller Implementation
 * Non-Inclusive -> does not allocate on Get* requests except for prefetches
 * No writebacks except dirty data
 * I = not present in the cache, E = present & clean, M = present & dirty
 *---------------------------------------------------------------------------------------------------------------------*/

/***********************************************************************************************************
 * Event handlers
 ***********************************************************************************************************/

bool Incoherent::handleGetS(MemEvent * event, bool inMSHR) {
    Addr addr = event->getBaseAddr();
    PrivateCacheLine * line = cacheArray_->lookup(addr, true);
    bool localPrefetch = event->isPrefetch() && (event->getRqstr() == cachename_);
    State state = line ? line->getState() : I;
    uint64_t sendTime = 0;
    MemEventStatus status = MemEventStatus::OK;

    if (mem_h_is_debug_event(event))
        eventDI.prefill(event->getID(), Command::GetS, (localPrefetch ? "-pref" : ""), addr, state);

    switch (state) {
        case I:
            if (localPrefetch)
                status = processCacheMiss(event, line, inMSHR);
            else
                status = inMSHR ? MemEventStatus::OK : allocateMSHR(event, false);
            if (status == MemEventStatus::OK) {
                if (!mshr_->getProfiled(addr)) {
                    stat_eventState[(int)Command::GetS][I]->addData(1);
                    notifyListenerOfAccess(event, NotifyAccessType::READ, NotifyResultType::MISS);
                    mshr_->setProfiled(addr);
                    stat_misses->addData(1);
                    stat_miss[0][(int)inMSHR]->addData(1);
                }
                recordLatencyType(event->getID(), LatType::MISS);
                sendTime = forwardMessage(event, event->getSize(), 0, nullptr);
                mshr_->setInProgress(addr);
                if (localPrefetch) { // Only case where we allocate a line
                    line->setState(IS);
                    line->setTimestamp(sendTime);
                }
                if (mem_h_is_debug_event(event))
                    eventDI.reason = "miss";
            }
            break;
        case E:
        case M:
            if (!inMSHR || mshr_->getProfiled(addr)) {
                notifyListenerOfAccess(event, NotifyAccessType::READ, NotifyResultType::HIT);
                stat_eventState[(int)Command::GetS][state]->addData(1);
                stat_hit[0][(int)inMSHR]->addData(1);
                stat_hits->addData(1);
            }
            if (localPrefetch) {
                statPrefetchRedundant->addData(1);
                recordPrefetchLatency(event->getID(), LatType::HIT);
                return DONE;
            }
            recordPrefetchResult(line, statPrefetchHit);
            recordLatencyType(event->getID(), LatType::HIT);

            sendTime = sendResponseUp(event, line->getData(), inMSHR, line->getTimestamp());
            line->setTimestamp(sendTime);
            if (mem_h_is_debug_event(event))
                eventDI.reason = "hit";
            cleanUpAfterRequest(event, inMSHR);
            break;
        default:
            if (!inMSHR)
                status = allocateMSHR(event, false);
            else if (mem_h_is_debug_event(event))
                eventDI.action = "Stall";
            break;
    }

    if (status == MemEventStatus::Reject) {
        if (localPrefetch) return false;
        sendNACK(event);
    }

    if (mem_h_is_debug_addr(addr) && line) {
        eventDI.newst = line->getState();
        eventDI.verboseline = line->getString();
    }

    return true;
}


bool Incoherent::handleGetX(MemEvent * event, bool inMSHR) {
    Addr addr = event->getBaseAddr();
    PrivateCacheLine * line = cacheArray_->lookup(addr, true);
    State state = line ? line->getState() : I;
    uint64_t sendTime = 0;
    MemEventStatus status = MemEventStatus::OK;

    if (mem_h_is_debug_event(event))
        eventDI.prefill(event->getID(), event->getCmd(), "", addr, state);

    switch (state) {
        case I:
            status = inMSHR ? MemEventStatus::OK : allocateMSHR(event, false);
            if (status == MemEventStatus::OK) {
                if (!mshr_->getProfiled(addr)) {
                    stat_eventState[(int)event->getCmd()][I]->addData(1);
                    notifyListenerOfAccess(event, NotifyAccessType::WRITE, NotifyResultType::MISS);
                    mshr_->setProfiled(addr);
                    if (event->getCmd() == Command::GetX)
                        stat_miss[1][(int)inMSHR]->addData(1);
                    else
                        stat_miss[2][(int)inMSHR]->addData(1);
                    stat_misses->addData(1);
                }
                recordLatencyType(event->getID(), LatType::MISS);
                forwardMessage(event, event->getSize(), 0, nullptr);
                mshr_->setInProgress(addr);
                if (mem_h_is_debug_event(event))
                    eventDI.reason = "miss";
            }
            break;
        case E:
        case M:
            if (!inMSHR || !mshr_->getProfiled(addr)) {
                notifyListenerOfAccess(event, NotifyAccessType::WRITE, NotifyResultType::HIT);
                stat_eventState[(int)event->getCmd()][I]->addData(1);
                if (event->getCmd() == Command::GetX)
                    stat_hit[1][(int)inMSHR]->addData(1);
                else    
                    stat_hit[2][(int)inMSHR]->addData(1);
                stat_hits->addData(1);
            }
            recordPrefetchResult(line, statPrefetchHit);
            sendTime = sendResponseUp(event, line->getData(), inMSHR, line->getTimestamp());
            line->setTimestamp(sendTime);
            recordLatencyType(event->getID(), LatType::HIT);

            if (mem_h_is_debug_event(event))
                eventDI.reason = "hit";
            cleanUpAfterRequest(event, inMSHR);
            break;
        default:
            if (!inMSHR)
                status = allocateMSHR(event, false);
            else if (mem_h_is_debug_event(event))
                eventDI.action = "Stall";
            break;
    }

    if (status == MemEventStatus::Reject)
        sendNACK(event);

    if (mem_h_is_debug_addr(addr) && line) {
        eventDI.newst = line->getState();
        eventDI.verboseline = line->getString();
    }

    return true;
}


bool Incoherent::handleGetSX(MemEvent * event, bool inMSHR) {
    return handleGetX(event, inMSHR);
}


bool Incoherent::handleFlushLine(MemEvent * event, bool inMSHR) {
    Addr addr = event->getBaseAddr();
    PrivateCacheLine * line = cacheArray_->lookup(addr, false);
    State state = line ? line->getState() : I;

    if (mem_h_is_debug_event(event))
        eventDI.prefill(event->getID(), Command::FlushLine, "", addr, state);

    MemEventStatus status = inMSHR ? MemEventStatus::OK : allocateMSHR(event, false);
    if (!inMSHR)
        stat_eventState[(int)Command::FlushLine][state]->addData(1);

    recordLatencyType(event->getID(), LatType::HIT);

    if (event->getEvict()) {
        doEvict(event, line);
        state = line->getState();
    }

    switch (state) {
        case I:
            if (status == MemEventStatus::OK) {
                forwardFlush(event, event->getEvict(), &(event->getPayload()), event->getDirty(), 0);
                mshr_->setInProgress(addr);
            }
            break;
        case E:
        case M:
            if (status == MemEventStatus::OK) {
                forwardFlush(event, state == M, line->getData(), state == M, 0);
                line->setState(S_B);
                mshr_->setInProgress(addr);
            }
            break;
        default:
            break;
    }

    if (status == MemEventStatus::Reject)
        sendNACK(event);

    if (mem_h_is_debug_addr(addr) && line) {
        eventDI.newst = line->getState();
        eventDI.verboseline = line->getString();
    }

    return true;
}


bool Incoherent::handleFlushLineInv(MemEvent * event, bool inMSHR) {
    Addr addr = event->getBaseAddr();
    PrivateCacheLine * line = cacheArray_->lookup(addr, false);
    State state = line ? line->getState() : I;

    if (mem_h_is_debug_event(event))
        eventDI.prefill(event->getID(), Command::FlushLine, "", addr, state);

    MemEventStatus status = inMSHR ? MemEventStatus::OK : allocateMSHR(event, false);
    if (!inMSHR)
        stat_eventState[(int)Command::FlushLineInv][state]->addData(1);

    recordLatencyType(event->getID(), LatType::HIT);

    if (event->getEvict()) {
        doEvict(event, line);
        state = line->getState();
    }

    switch (state) {
        case I:
            if (status == MemEventStatus::OK) {
                forwardFlush(event, event->getEvict(), &(event->getPayload()), event->getDirty(), 0);
                mshr_->setInProgress(addr);
            }
            break;
        case E:
        case M:
            if (status == MemEventStatus::OK) {
                recordPrefetchResult(line, statPrefetchEvict);
                forwardFlush(event, true, line->getData(), state == M, line->getTimestamp());
                line->setState(I_B);
                mshr_->setInProgress(addr);
            }
            break;
        default:
                break;
            }


    if (status == MemEventStatus::Reject)
        sendNACK(event);

    if (mem_h_is_debug_addr(addr) && line) {
        eventDI.newst = line->getState();
        eventDI.verboseline = line->getString();
    }

    return true;
}


bool Incoherent::handlePutE(MemEvent * event, bool inMSHR) {
    Addr addr = event->getBaseAddr();
    PrivateCacheLine * line = cacheArray_->lookup(addr, true);
    State state = line ? line->getState() : I;
    MemEventStatus status = MemEventStatus::OK;

    if (!inMSHR)
        stat_eventState[(int)Command::PutE][state]->addData(1);

    /* Our own writeback of this line may still be in flight to the next level. Serialize
     * this writeback behind it rather than re-installing the line now; see handlePutM. */
    if (!inMSHR && mshr_->pendingWriteback(addr)) {
        if (allocateMSHR(event, false) == MemEventStatus::Reject)
            sendNACK(event);
        return true;
    }

    switch (state) {
        case I:
            status = allocateLine(event, line, inMSHR);
            if (status == MemEventStatus::OK) {
                line->setData(event->getPayload(), 0);
                line->setState(E);
                if (sendWritebackAck_)
                    sendWritebackAck(event);
                cleanUpAfterRequest(event, inMSHR);
            }
            break;
        case E:
        case M:
            if (sendWritebackAck_)
                sendWritebackAck(event);
            cleanUpAfterRequest(event, inMSHR);
            break;
        default:
            if (!inMSHR)
                status = allocateMSHR(event, false);
    }

    if (status == MemEventStatus::Reject)
        sendNACK(event);

    if (mem_h_is_debug_addr(addr) && line) {
        eventDI.newst = line->getState();
        eventDI.verboseline = line->getString();
    }

    return true;
}


bool Incoherent::handlePutM(MemEvent * event, bool inMSHR) {
    Addr addr = event->getBaseAddr();
    PrivateCacheLine * line = cacheArray_->lookup(addr, true);
    State state = line ? line->getState() : I;
    MemEventStatus status = MemEventStatus::OK;

    if (!inMSHR)
        stat_eventState[(int)Command::PutM][state]->addData(1);

    /* Our own dirty writeback of this line may still be in flight to the next level
     * (tracked as a Writeback MSHR entry by handleEviction). Servicing this writeback now
     * would re-install the line while that PutM is outstanding, so a later eviction could
     * put a second PutM for the same address in flight and the level below may absorb the
     * two out of order -- the stale-data race the writeback ack exists to prevent. It also
     * leaves a Writeback at the MSHR front when cleanUpAfterRequest calls retry(), which
     * treats any non-Event front as an eviction-pointer list. Stall behind the writeback
     * instead; the AckPut pops it and replays this event. */
    if (!inMSHR && mshr_->pendingWriteback(addr)) {
        if (allocateMSHR(event, false) == MemEventStatus::Reject)
            sendNACK(event);
        return true;
    }

    switch (state) {
        case I:
            status = allocateLine(event, line, inMSHR);
            if (status == MemEventStatus::OK) {
                line->setData(event->getPayload(), 0);
                line->setState(M);
                if (sendWritebackAck_)
                    sendWritebackAck(event);
                cleanUpAfterRequest(event, inMSHR);
            }
            break;
        case E:
            line->setState(M);
        case M:
            line->setData(event->getPayload(), 0);
            if (sendWritebackAck_)
                sendWritebackAck(event);
            cleanUpAfterRequest(event, inMSHR);
            break;
        default:
            if (!inMSHR)
                status = allocateMSHR(event, false);
    }

    if (status == MemEventStatus::Reject)
        sendNACK(event);

    if (mem_h_is_debug_addr(addr) && line) {
        eventDI.newst = line->getState();
        eventDI.verboseline = line->getString();
    }

    return true;
}


bool Incoherent::handleAckPut(MemEvent * event, bool inMSHR) {
    // Clears the in-flight-writeback MSHR entry inserted at eviction time and
    // replays any request that stalled behind it.
    cleanUpAfterResponse(event);
    return true;
}

bool Incoherent::handleGetSResp(MemEvent * event, bool inMSHR) {
    Addr addr = event->getBaseAddr();
    PrivateCacheLine * line = cacheArray_->lookup(addr, false);
    State state = line ? line->getState() : I;
    
    if (mem_h_is_debug_event(event))
        eventDI.prefill(event->getID(), Command::GetSResp, "", addr, state);

    stat_eventState[(int)Command::GetSResp][state]->addData(1);

    MemEvent * req = static_cast<MemEvent*>(mshr_->getFrontEvent(addr));
    req->setFlags(event->getMemFlags());

    sendResponseUp(req, &event->getPayload(), true, 0);

    if (line) {
        line->setState(E);
        line->setData(event->getPayload(), 0);
        // Has to be a local prefetch
        line->setPrefetch(true);
        recordPrefetchLatency(req->getID(), LatType::MISS);
    }

    cleanUpAfterResponse(event);

    if (mem_h_is_debug_addr(addr) && line) {
        eventDI.newst = line->getState();
        eventDI.verboseline = line->getString();
    }

    return true;
}


bool Incoherent::handleGetXResp(MemEvent * event, bool inMSHR) {
    Addr addr = event->getBaseAddr();
    PrivateCacheLine * line = cacheArray_->lookup(addr, false);
    State state = line ? line->getState() : I;

    if (mem_h_is_debug_event(event))
        eventDI.prefill(event->getID(), Command::GetXResp, "", addr, state);

    stat_eventState[(int)Command::GetXResp][state]->addData(1);

    MemEvent * req = static_cast<MemEvent*>(mshr_->getFrontEvent(addr));
    req->setFlags(event->getMemFlags());

    sendResponseUp(req, &event->getPayload(), true, 0);

    cleanUpAfterResponse(event);

    return true;
}


bool Incoherent::handleFlushLineResp(MemEvent * event, bool inMSHR) {
    Addr addr = event->getBaseAddr();
    PrivateCacheLine * line = cacheArray_->lookup(addr, false);
    State state = line ? line->getState() : I;

    if (mem_h_is_debug_event(event))
        eventDI.prefill(event->getID(), Command::FlushLineResp, "", addr, state);

    stat_eventState[(int)Command::FlushLineResp][state]->addData(1);

    MemEvent * req = static_cast<MemEvent*>(mshr_->getFrontEvent(addr));

    switch (state) {
        case I:
            break;
        case I_B:
            line->setState(I);
            cacheArray_->deallocate(line);
            break;
        case S_B:
            line->setState(E);
            break;
        default:
            debug->fatal(CALL_INFO, -1, "%s, Error: Received FlushLineResp in unhandled state '%s'. Event: %s. Time = %" PRIu64 "ns\n",
                    getName().c_str(), StateString[state], event->getVerboseString().c_str(), getCurrentSimTimeNano());
    }

    sendResponseUp(req, nullptr, true, timestamp_, Command::FlushLineResp, event->success());

    if (mem_h_is_debug_addr(addr) && line) {
        eventDI.newst = line->getState();
        eventDI.verboseline = line->getString();
    }

    cleanUpAfterResponse(event);

    return true;
}


/* We're using NULLCMD to signal an internally generated event - in this case an eviction */
bool Incoherent::handleNULLCMD(MemEvent* event, bool inMSHR) {
    Addr oldAddr = event->getAddr();
    Addr newAddr = event->getBaseAddr();

    PrivateCacheLine * line = cacheArray_->lookup(oldAddr, false);
    printLine(event->getBaseAddr());
    bool evicted = handleEviction(newAddr, line, eventDI);
    if (evicted) {
        notifyListenerOfEvict(line->getAddr(), lineSize_, event->getInstructionPointer());
        /* The waiter is only replayable if it is still the front entry for newAddr. A
         * writeback of newAddr's own line is pushed in *front* of it (insertWriteback), and
         * then getFrontEvent returns null -- a null in the retry buffer segfaults the cache
         * on the next clock tick. Leave it parked: the AckPut pops the writeback and replays
         * it (handleAckPut -> cleanUpAfterResponse -> retry), so no wakeup is lost. */
        if (mshr_->getFrontType(newAddr) == MSHREntryType::Event)
            retryBuffer_.push_back(mshr_->getFrontEvent(newAddr));
        if (mshr_->removeEvictPointer(oldAddr, newAddr))
            retry(oldAddr);
    } else { // Could be stalling for a new address or locked line
        if (oldAddr != line ->getAddr()) { // We're waiting for a new line now...
            if (mem_h_is_debug_addr(oldAddr) || mem_h_is_debug_addr(line->getAddr()) || mem_h_is_debug_addr(newAddr))
                debug->debug(_L8_, "\tAddr 0x%" PRIx64 " now waiting for 0x%" PRIx64 " instead of 0x%" PRIx64 "\n",
                        oldAddr, line->getAddr(), newAddr);
            mshr_->insertEviction(line->getAddr(), newAddr);
            if (mshr_->removeEvictPointer(oldAddr, newAddr))
                retry(oldAddr);
        }
    }

    printLine(event->getBaseAddr());
    delete event;
    return true;
}


bool Incoherent::handleNACK(MemEvent* event, bool inMSHR) {
    MemEvent* nackedEvent = event->getNACKedEvent();
    Addr addr = nackedEvent->getBaseAddr();
    PrivateCacheLine * line = cacheArray_->lookup(addr, false);
    State state = line ? line->getState() : I;

    if (mem_h_is_debug_event(event) || mem_h_is_debug_event(nackedEvent))
        eventDI.prefill(event->getID(), Command::NACK, "", addr, state);

    delete event;

    resendEvent(nackedEvent, false); // Re-send since we don't have races that make events redundant

    return true;
}


/***********************************************************************************************************
 * MSHR & CacheArray management
 ***********************************************************************************************************/

MemEventStatus Incoherent::processCacheMiss(MemEvent * event, PrivateCacheLine* &line, bool inMSHR) {
    MemEventStatus status = inMSHR ? MemEventStatus::OK : allocateMSHR(event, false);
    if (inMSHR && mshr_->getFrontEvent(event->getBaseAddr()) != event) {
        if (mem_h_is_debug_event(event))
            eventDI.action = "Stall";
        return MemEventStatus::Stall;
    }

    if (status == MemEventStatus::OK && !line) {
        status = allocateLine(event, line, inMSHR);
    }
    return status;
}

MemEventStatus Incoherent::allocateLine(MemEvent * event, PrivateCacheLine* &line, bool inMSHR) {
    evictDI.prefill(event->getID(), Command::Evict, "", 0, I);

    bool evicted = handleEviction(event->getBaseAddr(), line, evictDI);

    if (mem_h_is_debug_event(event) || mem_h_is_debug_addr(line->getAddr())) {
        evictDI.newst = line->getState();
        evictDI.verboseline = line->getString();
        evictDI.action = eventDI.action;
        evictDI.reason = eventDI.reason;
    }

    if (evicted) {
        notifyListenerOfEvict(line->getAddr(), lineSize_, event->getInstructionPointer());
        cacheArray_->replace(event->getBaseAddr(), line);
        if (mem_h_is_debug_event(event))
            printDebugAlloc(true, event->getBaseAddr(), "");
        return MemEventStatus::OK;
    } else {
        if (inMSHR || mshr_->insertEvent(event->getBaseAddr(), event, -1, false, true) != -1) {
            mshr_->insertEviction(line->getAddr(), event->getBaseAddr());
            if (inMSHR)
                mshr_->setStalledForEvict(event->getBaseAddr(), true);
            if (mem_h_is_debug_event(event)) {
                eventDI.action = "Stall";
                std::stringstream reason;
                reason << "evict 0x" << std::hex << line->getAddr();
                eventDI.reason = reason.str();
            }
            return MemEventStatus::Stall;
        }
        if (mem_h_is_debug_event(event) || mem_h_is_debug_addr(line->getAddr()))
            printDebugInfo(&evictDI);
        return MemEventStatus::Reject;
    }
}


bool Incoherent::handleEviction(Addr addr, PrivateCacheLine* &line, dbgin &diStruct) {
    if (!line)
        line = cacheArray_->findReplacementCandidate(addr);

    State state = line->getState();

    if (mem_h_is_debug_addr(addr) || mem_h_is_debug_addr(line->getAddr())) {
        diStruct.oldst = state;
        diStruct.addr = line->getAddr();
    }

    stat_evict[state]->addData(1);

    switch (state) {
        case I:
            if (mem_h_is_debug_addr(addr) || mem_h_is_debug_addr(line->getAddr())) {
                diStruct.action = "None";
                diStruct.reason = "already idle";
            }
            return true;
        case E:
            if (!silentEvictClean_) {
                sendWriteback(Command::PutE, line, false);
                if (mem_h_is_debug_addr(line->getAddr()))
                    printDebugAlloc(false, line->getAddr(), "Writeback");
            } else if (mem_h_is_debug_addr(line->getAddr()))
                printDebugAlloc(false, line->getAddr(), "Drop");
            line->setState(I);
            break;
        case M:
            /* A tracked writeback is push_fronted into this line's MSHR register. That is
             * fine ahead of eviction pointers (removeEvictPointer expects it), but it must
             * not displace a queued request: the front entry is what handleNULLCMD replays,
             * what retry() wakes, and what carries the in-progress/stalled-for-evict state.
             * Leave the line alone until the queue drains -- the requester parks on this
             * address and the eviction is retried from its eviction pointer. */
            if (recvWritebackAck_ && mshr_->exists(line->getAddr()) &&
                    mshr_->getFrontType(line->getAddr()) == MSHREntryType::Event) {
                if (mem_h_is_debug_addr(line->getAddr()))
                    printDebugAlloc(false, line->getAddr(), "InProg, queued request");
                return false;
            }
            sendWriteback(Command::PutM, line, true);
            // Track the in-flight writeback so a subsequent request to this line
            // stalls until memory has absorbed it (and acks). Without this, a racing
            // read can reach memory before the writeback lands and, with no
            // coherence, the stale value is cached permanently.
            if (recvWritebackAck_)
                mshr_->insertWriteback(line->getAddr(), false);
            line->setState(I);
            if (mem_h_is_debug_addr(line->getAddr()))
                printDebugAlloc(false, line->getAddr(), "Writeback");
            break;
        default:
            if (mem_h_is_debug_addr(line->getAddr())) {
                std::stringstream note;
                note << "InProg, " << StateString[state];
                printDebugAlloc(false, line->getAddr(), note.str());
            }
            return false;
    }

    recordPrefetchResult(line, statPrefetchEvict);
    return true;
}


void Incoherent::cleanUpAfterRequest(MemEvent * event, bool inMSHR) {
    Addr addr = event->getBaseAddr();

    if (inMSHR) {
        if (event->isPrefetch() && event->getRqstr() == cachename_) outstandingPrefetches_--;
        mshr_->removeFront(addr);
    }

    delete event;

    /* Replay any waiting events */
    retry(addr);
}


void Incoherent::cleanUpAfterResponse(MemEvent * event) {
    Addr addr = event->getBaseAddr();

    /* Clean up MSHR */
    MemEvent * req = nullptr;
    if (mshr_->getFrontType(addr) == MSHREntryType::Event)
        req = static_cast<MemEvent*>(mshr_->getFrontEvent(addr));

    mshr_->removeFront(addr);
    delete event;

    if (req) {
        if (req->isPrefetch() && req->getRqstr() == cachename_) outstandingPrefetches_--;
        delete req;
    }
    retry(addr);
}


void Incoherent::retry(Addr addr) {
    if (mshr_->exists(addr)) {
        if (mshr_->getFrontType(addr) == MSHREntryType::Event) {
            if (!mshr_->getInProgress(addr))
                retryBuffer_.push_back(mshr_->getFrontEvent(addr));
        /* A Writeback at the front means our own writeback of this line is still in flight;
         * it is not an eviction-pointer list. Anything queued behind it is replayed when the
         * AckPut pops it (handleAckPut -> cleanUpAfterResponse -> retry), so skip it here.
         * Matches IncoherentL1::retry and the MESI managers. */
        } else if (!(mshr_->pendingWriteback(addr))) { // Pointer -> another request is waiting to evict this address
            std::list<Addr>* evictPointers = mshr_->getEvictPointers(addr);
            for (std::list<Addr>::iterator it = evictPointers->begin(); it != evictPointers->end(); it++) {
                MemEvent * ev = new MemEvent(cachename_, addr, *it, Command::NULLCMD);
                retryBuffer_.push_back(ev);
            }
        }
    }
}


void Incoherent::doEvict(MemEvent * event, PrivateCacheLine * line) {
    State state = line ? line->getState() : I;

    if (state == E || state == M) {
        if (event->getDirty()) {
            line->setState(M);
            line->setData(event->getPayload(), 0);
        }

        event->setEvict(false);
    }
}

/***********************************************************************************************************
 * Event creation and send
 ***********************************************************************************************************/

SimTime_t Incoherent::sendResponseUp(MemEvent * event, vector<uint8_t> * data, bool inMSHR, SimTime_t time, Command cmd, bool success) {
    MemEvent * responseEvent = event->makeResponse();
    if (cmd != Command::NULLCMD)
        responseEvent->setCmd(cmd);

    if (data) {
        responseEvent->setPayload(*data);
        responseEvent->setSize(data->size());
    }

    if (!success)
        responseEvent->setFail();

    if (time < timestamp_) time = timestamp_;
    SimTime_t deliveryTime = time + (inMSHR ? mshrLatency_ : accessLatency_);
    forwardByDestination(responseEvent, deliveryTime);

    if (mem_h_is_debug_event(event))
        eventDI.action = "Respond";

    return deliveryTime;
}


void Incoherent::sendWriteback(Command cmd, PrivateCacheLine * line, bool dirty) {
    MemEvent * writeback = new MemEvent(cachename_, line->getAddr(), line->getAddr(), cmd);
    writeback->setSize(lineSize_);

    uint64_t latency = tagLatency_;

    if (dirty) {
        writeback->setPayload(*(line->getData()));
        writeback->setDirty(dirty);

        latency = accessLatency_;
    }

    writeback->setRqstr(cachename_);

    uint64_t time = (timestamp_ > line->getTimestamp()) ? timestamp_ : line->getTimestamp();
    time += latency;
    forwardByAddress(writeback, time);
    line->setTimestamp(time-1);
}


void Incoherent::forwardFlush(MemEvent * event, bool evict, std::vector<uint8_t>* data, bool dirty, uint64_t time) {
    MemEvent * flush = new MemEvent(*event);

    uint64_t latency = tagLatency_;
    if (evict) {
        flush->setEvict(true);
        flush->setPayload(*data);
        flush->setDirty(dirty);
        latency = accessLatency_;
    } else {
        flush->setPayload(0, nullptr);
    }

    uint64_t sendTime = timestamp_ + latency;
    forwardByAddress(flush, sendTime);

    if (mem_h_is_debug_addr(event->getBaseAddr()))
        eventDI.action = "Forward";
}


void Incoherent::sendWritebackAck(MemEvent * event) {
    MemEvent * ack = event->makeResponse();

    uint64_t time = timestamp_ + tagLatency_;
    forwardByDestination(ack, time);
    
    if (mem_h_is_debug_event(event))
        eventDI.action = "Ack";
}

/*----------------------------------------------------------------------------------------------------------------------
 *  Override message send functions with versions that record statistics & call parent class
 *---------------------------------------------------------------------------------------------------------------------*/
void Incoherent::forwardByAddress(MemEventBase* ev, Cycle_t timestamp) {
    stat_eventSent[(int)ev->getCmd()]->addData(1);
    CoherenceController::forwardByAddress(ev, timestamp);
}

void Incoherent::forwardByDestination(MemEventBase* ev, Cycle_t timestamp) {
    stat_eventSent[(int)ev->getCmd()]->addData(1);
    CoherenceController::forwardByDestination(ev, timestamp);
}


/*************************
 * Helper functions
 *************************/

MemEventInitCoherence * Incoherent::getInitCoherenceEvent() {
    // (src, type, inclusive, sends WB Acks, expects WB Acks, line size, tracks presence)
    // sends-WB-Acks = true: acknowledge writebacks from the level above so it can serialize a
    // same-line request behind an in-flight dirty writeback (handlePutM already sends the ack
    // when sendWritebackAck_ is negotiated on).
    return new MemEventInitCoherence(cachename_, Endpoint::Cache, false, true, false, lineSize_, true);
}

void Incoherent::recordPrefetchResult(PrivateCacheLine * line, Statistic<uint64_t>* stat) {
    if (line->getPrefetch()) {
        stat->addData(1);
        line->setPrefetch(false);
    }
}

void Incoherent::recordLatency(Command cmd, int type, uint64_t latency) {
    if (type == -1)
        return;

    switch (cmd) {
        case Command::GetS:
            stat_latencyGetS[type]->addData(latency);
            break;
        case Command::GetX:
            stat_latencyGetX[type]->addData(latency);
            break;
        case Command::GetSX:
            stat_latencyGetSX[type]->addData(latency);
            break;
        case Command::FlushLine:
            stat_latencyFlushLine->addData(latency);
            break;
        case Command::FlushLineInv:
            stat_latencyFlushLineInv->addData(latency);
            break;
        default:
            break;
    }
}

void Incoherent::printLine(Addr addr) { }

