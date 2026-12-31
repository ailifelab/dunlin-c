/* 用真实 Command 渲染器覆盖中日韩宽字符、组合音标和过长标签。 */
#include "../dunlin-command/src/view.h"

int main(void) {
    const char *labels[] = {"Identity", "Título", "模型", "權限", "Ti\u0301tulo", "Configuración extensa"};
    cli_view_locale();
    for (size_t i = 0; i < sizeof labels / sizeof labels[0]; i++)
        cli_view_field(labels[i], "value");
    cli_view_record("工作区：", "abcdefghij");
    return 0;
}
