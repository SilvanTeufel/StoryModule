// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "StoryModule.h"
#include "StoryLog.h"

DEFINE_LOG_CATEGORY(LogStory);

#define LOCTEXT_NAMESPACE "FStoryModule"

void FStoryModule::StartupModule()
{
}

void FStoryModule::ShutdownModule()
{
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FStoryModule, StoryModule)
