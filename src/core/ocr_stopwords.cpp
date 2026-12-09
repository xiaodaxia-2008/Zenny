#include "ocr_stopwords.h"
#include <unordered_set>

namespace zenny::core
{
namespace
{
static const std::unordered_set<std::string_view> chineseStopWords = {
    "一个", "可以",   "没有", "如果", "因为", "所以", "但是", "而且", "然后",
    "应该", "需要",   "已经", "正在", "还是", "只是", "可是", "不过", "什么",
    "怎么", "为什么", "如何", "这个", "那个", "这些", "那些", "这里", "那里",
    "他们", "它们",   "她们", "自己", "知道", "成为", "就是", "不是", "都是",
    "也是", "还有",   "在于", "对于", "关于", "之后", "之前", "同时", "其中",
    "通过", "虽然",   "当时", "并且", "以及", "或者", "包括", "基础", "之间",
    "作为", "可能",   "进行", "提供", "支持", "使用", "由于", "这样", "那样",
    "方面", "部分",   "功能", "表示", "进入", "选择", "删除", "添加", "新建",
    "打开", "关闭",   "保存", "取消", "确定", "确认", "上传", "下载", "设置",
    "更多", "全部",   "其他", "编辑", "查看", "帮助", "返回", "完成", "提交",
    "重置", "搜索",   "筛选", "排序", "应用", "默认", "当前", "项目", "文件",
    "目录", "路径",   "名称", "类型", "大小", "修改", "创建", "访问", "属性",
    "信息", "状态",   "错误", "警告", "成功", "失败", "等待", "加载", "处理",
    "输出", "输入",   "读取", "写入", "复制", "粘贴", "剪切", "撤销", "重做",
    "替换", "查找",   "转到", "行号", "列号", "位置", "消息", "内容", "参数",
    "版本", "记住",   "重试", "忽略", "中止", "刷新", "退出", "选项", "首选项",
};

static const std::unordered_set<std::string_view> englishStopWords = {
    "the",     "and",   "for",   "are",   "but",    "not",   "you",   "all",
    "can",     "has",   "was",   "were",  "had",    "did",   "will",  "may",
    "its",     "that",  "this",  "with",  "from",   "have",  "been",  "more",
    "some",    "they",  "them",  "their", "what",   "when",  "where", "which",
    "who",     "how",   "than",  "into",  "should", "could", "about", "also",
    "just",    "over",  "such",  "each",  "only",   "other", "than",  "then",
    "very",    "well",  "here",  "there", "these",  "those", "does",  "must",
    "shall",   "said",  "now",   "still", "even",   "much",  "too",   "way",
    "make",    "made",  "like",  "long",  "take",   "used",  "back",  "many",
    "same",    "first", "last",  "next",  "new",    "old",   "good",  "high",
    "low",     "big",   "small", "own",   "see",    "set",   "put",   "get",
    "let",     "part",  "end",   "while", "since",  "until", "after", "before",
    "between", "under", "above", "down",  "off",    "out",   "top",   "bottom",
    "line",    "file",  "run",   "use",   "try",    "one",   "two",   "also",
    "per",     "say",   "got",
};
} // namespace

bool isChineseOcrStopWord(std::string_view word)
{
    return chineseStopWords.contains(word);
}

bool isEnglishOcrStopWord(std::string_view word)
{
    return englishStopWords.contains(word);
}
} // namespace zenny::core
