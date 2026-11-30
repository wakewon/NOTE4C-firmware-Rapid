#pragma once
extern int test_view;
struct Settings {Settings(const char*,bool){} int GetInt(const char*,int){return test_view;} void SetInt(const char*,int v){test_view=v;}};
