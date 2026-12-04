#pragma once

#include "core/LevelData.h"

struct Levels {
    QList<LevelData> stages;
    QString source;
};

Levels loadLevels(const QString &applicationDirectory);
std::optional<LevelData> createStageTutorial(int stageIndex);
LevelData createInkPrototypeLevel();
LevelData createBorrowStepLevel();
LevelData createVersoLevel();
LevelData createVersoStairsLevel();
LevelData createVersoFinaleLevel();
LevelLayout placeLevel(const LevelData &level, const QSize &workArea);
