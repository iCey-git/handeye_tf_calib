# 快速参考 - HandEye标定工具

## 🎮 快捷键速查表

```
┌─────────────┬──────────────────────────────────┐
│ 按键        │ 功能                              │
├─────────────┼──────────────────────────────────┤
│ SPACE       │ 💾 保存当前样本                   │
│ C           │ 🔧 手动执行标定                   │
│ R           │ 🔄 重置（清除所有样本）          │
│ ESC         │ ❌ 退出程序                       │
└─────────────┴──────────────────────────────────┘
```

## 🎬 标定流程

### 方案1：手动采集（推荐，可控性强）
```
1️⃣  启动：ros2 launch handeye_tf_calib handeye_tf.launch.py
2️⃣  移动标定板到不同位姿
3️⃣  看到绿色"DETECTED"时，按SPACE保存
4️⃣  重复2-3步直到收集20个样本
5️⃣  按C键执行标定
6️⃣  查看输出文件：/tmp/handeye_result.yaml
```

### 方案2：自动采集（更快，需调试参数）
```
1️⃣  修改 config/handeye_tf.yaml：
    auto_save_enabled: true
    min_samples: 20

2️⃣  启动：ros2 launch handeye_tf_calib handeye_tf.launch.py
3️⃣  移动标定板，系统自动采集和标定
```

## 🔍 GUI窗口显示

```
┌────────────────────────────────────────┐
│  摄像头画面 + 棋盘检测结果             │
│                                        │
│  绿色方框 = 检测到的棋盘角点           │
│  红色"NOT DETECTED" = 未检测到         │
│  绿色"DETECTED" = 已检测               │
│                                        │
│  Samples: 5/20                        │
│                                        │
│  SPACE:Save  C:Calib  R:Reset  ESC:Ex│
└────────────────────────────────────────┘
```

## ⚡ 性能改进说明

| 特性 | 改进方案 |
|------|---------|
| 识别卡顿 | ✅ 异步后台处理 |
| 高分辨率 | ✅ 自动缩放优化 |
| UI响应 | ✅ 独立GUI线程 |
| 同步问题 | ✅ 互斥锁保护 |

## 📊 状态指示

| 显示内容 | 含义 |
|---------|------|
| DETECTED (绿) | 可以按SPACE保存 |
| NOT DETECTED (红) | 目标未在视野内或检测失败 |
| Samples: X/20 | 已采集X个样本，需要20个 |

## ⚙️ 关键参数

```yaml
# config/handeye_tf.yaml

# 最重要的参数
min_samples: 20                 # 标定需要的样本数
auto_save_enabled: false        # true=自动, false=手动

# 硬件配置
pattern_cols: 11                # 棋盘宽度（内角点）
pattern_rows: 8                 # 棋盘高度（内角点）
square_size_mm: 20.0            # 棋盘格尺寸(mm)

# 话题配置
image_topic: /image_raw         # 修改为实际摄像头话题
camera_info_topic: /camera_info # 修改为实际相机信息话题
```

## 🐛 常见问题速解

### Q: GUI不显示？
**A:** 检查 `show_debug: true` 是否在配置文件中

### Q: 总是NOT DETECTED？
**A:** 
1. 确认棋盘在摄像头视野内
2. 检查 pattern_cols/pattern_rows 是否正确
3. 调整光照条件

### Q: 按SPACE没反应？
**A:** 
1. 检查是否检测到目标（应显示绿色DETECTED）
2. 确保窗口有焦点（点击窗口）

### Q: 程序运行缓慢？
**A:** 尝试这些参数：
```yaml
tf_timeout_ms: 100              # 增加超时
auto_save_enabled: true         # 自动模式
min_samples: 10                 # 减少样本数
```

## 📂 输出文件位置

标定完成后，查看：
```
/tmp/handeye_result.yaml        # 默认输出位置
```

包含的内容：
- `R_camera2gimbal` - 摄像头到夹持器的旋转矩阵
- `t_camera2gimbal_m` - 平移向量（米）
- `R_board2world` - 标定板到世界坐标系的旋转
- `t_board2world_m` - 平移向量（米）
- `samples_used` - 使用的样本数

## 🚀 一键启动命令

```bash
# 编译
cd ~/handeye_tf_calib && colcon build --symlink-install

# 运行
source install/setup.bash
ros2 launch handeye_tf_calib handeye_tf.launch.py
```

## 📖 详细文档

- **GUI_USAGE.md** - 完整使用说明
- **IMPROVEMENTS.md** - 技术改进详解

---
**版本：v2.0 (GUI + Save + 性能优化)**
