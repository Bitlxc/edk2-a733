#include "../a733_smhc_protocol.h"

int main(void)
{
    unsigned long word = 0;
    unsigned long expected;
    unsigned char sample[4] = { 0x12, 0x34, 0x56, 0x78 };
    unsigned char decoded[4] = { 0, 0, 0, 0 };

    expected = 52UL | A733_SMHC_CMD_WAIT_PRE_OVER |
               A733_SMHC_CMD_RESP_EXPIRE | A733_SMHC_CMD_CHECK_CRC |
               A733_SMHC_CMD_START;
    if (!A733SmhcBuildCommandWord(52, 1, 0, 1, 0, 0, 0, &word) || word != expected) return 1;

    expected = 5UL | A733_SMHC_CMD_WAIT_PRE_OVER |
               A733_SMHC_CMD_RESP_EXPIRE | A733_SMHC_CMD_START;
    if (!A733SmhcBuildCommandWord(5, 1, 0, 0, 0, 0, 0, &word) || word != expected) return 2;

    expected = 53UL | A733_SMHC_CMD_WAIT_PRE_OVER |
               A733_SMHC_CMD_RESP_EXPIRE | A733_SMHC_CMD_CHECK_CRC |
               A733_SMHC_CMD_DATA_EXPIRE | A733_SMHC_CMD_START;
    if (!A733SmhcBuildCommandWord(53, 1, 0, 1, 1, 0, 0, &word) || word != expected) return 3;

    if (A733SmhcBuildCommandWord(0, 0, 1, 0, 0, 0, 0, &word)) return 4;
    if (A733SmhcBuildCommandWord(0, 0, 0, 1, 0, 0, 0, &word)) return 5;
    if (A733SmhcBuildCommandWord(0, 0, 0, 0, 0, 1, 0, &word)) return 6;
    if (A733SmhcBuildCommandWord(0, 0, 0, 0, 0, 0, 1, &word)) return 7;
    if (A733SmhcBuildCommandWord(64, 0, 0, 0, 0, 0, 0, &word)) return 8;
    if (A733SmhcBuildCommandWord(0, 0, 0, 0, 0, 0, 0, 0)) return 9;

    if (A733SmhcPackFifoWord(sample, 4) != 0x78563412UL) return 10;
    if (A733SmhcPackFifoWord(sample, 3) != 0x00563412UL) return 11;
    A733SmhcUnpackFifoWord(0x78563412UL, decoded, 4);
    if (decoded[0] != 0x12 || decoded[1] != 0x34 ||
        decoded[2] != 0x56 || decoded[3] != 0x78) return 12;
    A733SmhcUnpackFifoWord(0x00563412UL, decoded, 3);
    if (decoded[0] != 0x12 || decoded[1] != 0x34 || decoded[2] != 0x56) return 13;
    if (A733SmhcPackFifoWord(sample, 5) != 0) return 14;

    if (!A733SmhcCmd53MatchesTransfer(0x10000000UL, 0, 512, 1)) return 15;
    if (A733SmhcCmd53MatchesTransfer(0x10000000UL, 0, 511, 1)) return 16;
    if (!A733SmhcCmd53MatchesTransfer(0x90000003UL, 1, 3, 1)) return 17;
    if (A733SmhcCmd53MatchesTransfer(0x10000003UL, 1, 3, 1)) return 18;
    if (!A733SmhcCmd53MatchesTransfer(0x180001FFUL, 0, 512, 511)) return 19;
    if (A733SmhcCmd53MatchesTransfer(0x18000000UL, 0, 512, 512)) return 20;
    if (A733SmhcCmd53MatchesTransfer(0x10000003UL, 0, 3, 3)) return 21;

    expected = A733_SMHC_CMD_SEND_INIT | A733_SMHC_CMD_START;
    if (!A733SmhcBuildCommandWord(0, 0, 0, 0, 0, 0, 0, &word) || word != expected) return 22;
    if (A733SmhcBuildCommandWord(0, 1, 0, 1, 0, 0, 0, &word)) return 23;

    return 0;
}
