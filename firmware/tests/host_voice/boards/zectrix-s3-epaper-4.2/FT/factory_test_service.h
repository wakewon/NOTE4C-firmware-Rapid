#pragma once
class FactoryTestService {
public:
    static FactoryTestService& Instance() { static FactoryTestService service; return service; }
    bool IsRunning() { return false; }
};
