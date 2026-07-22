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

#include "sst_config.h"
#include "nbprefetch.h"

#include <stdint.h>
#include <vector>
#include <unordered_set>

#include "sst/core/params.h"
#include "sst/core/statapi/stataccumulator.h"

using namespace SST;
using namespace SST::MemHierarchy;
using namespace SST::Cassini;


NextBlockPrefetcher::NextBlockPrefetcher(ComponentId_t id, Params& params) : CacheListener(id, params) {
    requireLibrary("memHierarchy");

    blockSize = params.find<uint64_t>("cache_line_size", 64);

    statPrefetchEventsIssued = registerStatistic<uint64_t>("prefetches_issued");
    statMissEventsProcessed  = registerStatistic<uint64_t>("miss_events_processed");
    statHitEventsProcessed   = registerStatistic<uint64_t>("hit_events_processed");
    statPrefetchUsed         = registerStatistic<uint64_t>("prefetches_used");
    statPrefetchUnused       = registerStatistic<uint64_t>("prefetches_unused");
}

NextBlockPrefetcher::~NextBlockPrefetcher() {}

void NextBlockPrefetcher::notifyAccess(const CacheListenerNotification& notify) {
    const NotifyAccessType notifyType = notify.getAccessType();
    const NotifyResultType notifyResType = notify.getResultType();
    const Addr addr = notify.getPhysicalAddress();
    const Addr lineAddr = addr - (addr % blockSize);

    if (notifyType == READ || notifyType == WRITE) { // regular access
        // Check if this address was prefetched before
        if (prefetchTable.find(lineAddr) != prefetchTable.end() && notifyResType != MISS) {
            // This line was prefetched and is now being accessed - success!
            statPrefetchUsed->addData(1);
            prefetchTable.erase(lineAddr);
        }
        
        if(notifyResType == MISS) {
            statMissEventsProcessed->addData(1);

            Addr nextBlockAddr = lineAddr + blockSize;
            std::vector<Event::HandlerBase*>::iterator callbackItr;
            statPrefetchEventsIssued->addData(1);
            
            // Add this address to our prefetch table to track it
            prefetchTable.insert(nextBlockAddr);

            // Cycle over each registered call back and notify them that we want to issue a prefetch request
            for(callbackItr = registeredCallbacks.begin(); callbackItr != registeredCallbacks.end(); callbackItr++) {
                // Create a new read request, we cannot issue a write because the data will get
                // overwritten and corrupt memory (even if we really do want to do a write)
                MemEvent* newEv = new MemEvent(getName(), nextBlockAddr, nextBlockAddr, Command::GetS);
                newEv->setSize(blockSize);
                newEv->setPrefetchFlag(true);
                (*(*callbackItr))(newEv);
            }
        } else {
            statHitEventsProcessed->addData(1);
        }
    } else if (notifyType == EVICT) {
        // Check if the evicted line was a prefetch we issued but was never used
        if (prefetchTable.find(lineAddr) != prefetchTable.end()) {
            statPrefetchUnused->addData(1);
            prefetchTable.erase(lineAddr);
        }
    }
}

void NextBlockPrefetcher::registerResponseCallback(Event::HandlerBase *handler) {
    registeredCallbacks.push_back(handler);
}

uint64_t getCount(Statistic<uint64_t>* stat) {
    AccumulatorStatistic<uint64_t>* accum = dynamic_cast<AccumulatorStatistic<uint64_t>*>(stat);
    if (accum) {
        return accum->getCount();
    }
    return 0; // Return 0 if the cast fails
}

void NextBlockPrefetcher::printStats(Output& out) {
    uint64_t issued = getCount(statPrefetchEventsIssued);
    uint64_t used   = getCount(statPrefetchUsed);
    uint64_t unused = getCount(statPrefetchUnused);

    out.output("NextBlockPrefetcher Statistics:\n");
    out.output("  Prefetches issued: %" PRIu64 "\n", issued);
    out.output("  Prefetches used: %" PRIu64 "\n", used);
    out.output("  Prefetches unused (evicted): %" PRIu64 "\n", unused);

    // Accuracy over resolved prefetches (used or evicted unused); prefetches
    // still resident at the end are neither and are excluded from the ratio.
    double accuracy = 0.0;
    uint64_t resolved = used + unused;
    if (resolved > 0) {
        accuracy = static_cast<double>(used) / resolved * 100.0;
    }
    out.output("  Prefetch accuracy: %.2f%%\n", accuracy);
}

void NextBlockPrefetcher::serialize_order(SST::Core::Serialization::serializer& ser) {
    CacheListener::serialize_order(ser);

    SST_SER(registeredCallbacks);
    SST_SER(blockSize);
    SST_SER(prefetchTable);
    SST_SER(statPrefetchEventsIssued);
    SST_SER(statMissEventsProcessed);
    SST_SER(statHitEventsProcessed);
    SST_SER(statPrefetchUsed);
    SST_SER(statPrefetchUnused);
}

