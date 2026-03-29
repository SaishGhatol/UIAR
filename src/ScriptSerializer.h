#pragma once
#include "Model.h"
#include <string>
#include <vector>

class ScriptSerializer {
public:
    static bool Save(const std::wstring& path, const std::vector<Step>& steps);
    static bool Load(const std::wstring& path, std::vector<Step>& steps);
};