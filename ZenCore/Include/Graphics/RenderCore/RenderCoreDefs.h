#pragma once
#include "ZenRender/Runtime/RenderFrameState.h"
#include "Utils/Errors.h"

namespace zen::rc
{
// Application loops retry declined frames, but not indefinitely. Updates the caller's
// count of consecutive declines; false once rendering should stop.
inline bool TrackDeclinedFrames(RenderFrameResult result, uint32_t& consecutiveDeclines)
{
    constexpr uint32_t kMaxConsecutiveDeclines = 8;

    consecutiveDeclines                        = result == RenderFrameResult::eDeclined ? consecutiveDeclines + 1 : 0;

    if (consecutiveDeclines > kMaxConsecutiveDeclines)
    {
        LOGE("Rendering stopped after {} consecutive declined frames", consecutiveDeclines);
    }

    return consecutiveDeclines <= kMaxConsecutiveDeclines;
}

// Interactive loops wait out a suspended surface. Scripted runs need every frame, so a
// suspension spends their decline budget and fails instead of finishing without rendering.
inline RenderFrameResult ScriptedFrameResult(RenderFrameResult result, bool scripted)
{
    return scripted && result == RenderFrameResult::eSuspended ? RenderFrameResult::eDeclined : result;
}
} // namespace zen::rc
