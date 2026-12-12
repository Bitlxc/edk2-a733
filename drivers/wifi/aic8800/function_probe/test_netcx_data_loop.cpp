#include "aic_netcx_data_loop.h"
#include <cstdio>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

struct Fixture {
    bool Stop{}, StopOnWait{}, LoseOnFirstRound{};
    unsigned Rounds{}, Waits{};
    NTSTATUS Ready{STATUS_SUCCESS}, StepStatus{STATUS_SUCCESS}, FirstWait{STATUS_SUCCESS};
    char Calls[16]{};
    unsigned Count{};

    void Log(char c) { if (Count < sizeof(Calls) - 1) Calls[Count++] = c; }

    NTSTATUS Run()
    {
        return AicNetCxRunDataLoop(Ready, [&] { return Stop; }, [&](AIC_NETCX_DATA_RESULT *result) {
            Log('R');
            ++Rounds;
            result->Phase = LoseOnFirstRound ? AicD80ConnectDisconnected : AicD80ConnectComplete;
            return StepStatus;
        }, [&] {
            Log('W');
            if (StopOnWait) Stop = true;
            return ++Waits == 1 ? FirstWait : STATUS_SUCCESS;
        }, [&] { Log('C'); }, [&](bool up) { Log(up ? 'U' : 'D'); },
            [&](const AIC_NETCX_DATA_RESULT *) { Log('L'); });
    }
};

int main()
{
    Fixture parked;
    parked.Stop = true;
    CHECK(parked.Run() == STATUS_SUCCESS && !parked.Rounds && !std::strcmp(parked.Calls, "C"));
    Fixture sleeping;
    sleeping.StopOnWait = true;
    CHECK(sleeping.Run() == STATUS_SUCCESS && sleeping.Rounds == 1 && !std::strcmp(sleeping.Calls, "RUWCD"));
    Fixture between;
    between.StopOnWait = true;
    between.FirstWait = STATUS_TIMEOUT;
    CHECK(between.Run() == STATUS_SUCCESS && between.Rounds == 1 && !std::strcmp(between.Calls, "RUWCD"));
    Fixture failed;
    failed.StepStatus = STATUS_IO_TIMEOUT;
    CHECK(failed.Run() == STATUS_IO_TIMEOUT && !std::strcmp(failed.Calls, "RC"));
    Fixture notReady;
    notReady.Ready = STATUS_UNSUCCESSFUL;
    CHECK(notReady.Run() == STATUS_UNSUCCESSFUL && !std::strcmp(notReady.Calls, "C"));
    Fixture lost;
    lost.LoseOnFirstRound = true;
    lost.FirstWait = STATUS_TIMEOUT;
    CHECK(lost.Run() == STATUS_SUCCESS && lost.Rounds == 2 && !std::strcmp(lost.Calls, "RLWRWC"));
    std::puts("NetAdapterCx worker loop mock passed: stop before/between rounds, exit cleanup, and one-shot link loss.");
    return 0;
}
