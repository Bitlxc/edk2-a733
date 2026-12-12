#include "../a733_smhc_protocol.h"

int A733ProtocolCompileProbe(void)
{
    unsigned long word = 0;
    if (!A733SmhcBuildCommandWord(52, 1, 0, 1, 0, 0, 0, &word)) return 0;
    if (!A733SmhcBuildCommandWord(53, 1, 0, 1, 1, 0, 0, &word)) return 0;
    return A733SmhcBuildCommandWord(5, 1, 0, 0, 0, 0, 0, &word);
}
