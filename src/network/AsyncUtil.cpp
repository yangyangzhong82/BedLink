#include "network/AsyncUtil.h"

// 游戏未导出该虚函数，但模组内构造 IAsyncResult 派生类时会生成 AsyncBase 的虚表并引用它。
// 此定义仅被本模组自身对象的基类虚表使用（ReadyAsyncResult 已覆写），不影响游戏内对象。
Bedrock::Threading::AsyncBase::DiagnosticInfo Bedrock::Threading::AsyncBase::getAsyncDiagnosticInfo() const {
    return {};
}
