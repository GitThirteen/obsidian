// =============================== //
//  OBSIDIAN - WATER SIMULATION    //
// =============================== //

[shader("compute")]
[numthreads(8, 8, 1)]
void computeMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    // TODO: Implement heightfield / FFT / Gerstner water simulation
}
