#pragma once
#include "Model.h"
#include "ElementResolver.h"
#include "InputExecutor.h"
#include <vector>

class PlaybackEngine {
public:
    PlaybackEngine(ElementResolver& resolver, InputExecutor& input);

    ValidationResult              Execute(const Step& step) const;
    std::vector<ValidationResult> ExecuteAll(const std::vector<Step>& steps) const;

private:
    ElementResolver& resolver_;
    InputExecutor&   input_;
};
