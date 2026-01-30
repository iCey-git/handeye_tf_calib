#include <rclcpp/rclcpp.hpp>

#include <sensor_msgs/msg/image.hpp>
#include <sensor_msgs/msg/camera_info.hpp>
#include <geometry_msgs/msg/transform_stamped.hpp>

#include <cv_bridge/cv_bridge.h>

#include <message_filters/subscriber.h>
#include <message_filters/sync_policies/approximate_time.h>
#include <message_filters/synchronizer.h>

#include <tf2_ros/buffer.h>
#include <tf2_ros/transform_listener.h>

#include <yaml-cpp/yaml.h>

#include <opencv2/opencv.hpp>
#include <opencv2/calib3d.hpp>

#include <Eigen/Dense>
#include <opencv2/core/eigen.hpp>

#include <fstream>
#include <string>
#include <vector>
#include <chrono>
#include <thread>
#include <atomic>

static std::vector<cv::Point3f> make_object_points_chessboard_m(
  int cols, int rows, double square_size_m)
{
  std::vector<cv::Point3f> obj;
  obj.reserve(cols * rows);
  for (int i = 0; i < rows; ++i)
    for (int j = 0; j < cols; ++j)
      obj.emplace_back(static_cast<float>(j * square_size_m),
                       static_cast<float>(i * square_size_m),
                       0.0f);
  return obj;
}

static std::vector<cv::Point3f> make_object_points_circles_m(
  int cols, int rows, double center_dist_m)
{
  std::vector<cv::Point3f> obj;
  obj.reserve(cols * rows);
  for (int i = 0; i < rows; ++i)
    for (int j = 0; j < cols; ++j)
      obj.emplace_back(static_cast<float>(j * center_dist_m),
                       static_cast<float>(i * center_dist_m),
                       0.0f);
  return obj;
}

// Forward declaration for mouse callback
static void mouse_callback(int event, int x, int y, int flags, void* userdata)
{
  if (event == cv::EVENT_LBUTTONDOWN) {
    // Could implement additional functionality here
  }
}

class HandEyeTfNode : public rclcpp::Node
{
public:
  HandEyeTfNode()
  : Node("handeye_tf_node"),
    tf_buffer_(this->get_clock()),
    tf_listener_(tf_buffer_)
  {
    // topics
    image_topic_ = declare_parameter<std::string>("image_topic", "/image_raw");
    camera_info_topic_ = declare_parameter<std::string>("camera_info_topic", "/camera_info");

    // frames
    world_frame_ = declare_parameter<std::string>("world_frame", "world");
    gimbal_frame_ = declare_parameter<std::string>("gimbal_frame", "gimbal_link");
    camera_frame_ = declare_parameter<std::string>("camera_frame", "camera_link");
    board_frame_  = declare_parameter<std::string>("board_frame",  "calibration_board");

    // target
    target_type_ = declare_parameter<std::string>("target_type", "chessboard"); // chessboard|circles
    pattern_cols_ = declare_parameter<int>("pattern_cols", 9);
    pattern_rows_ = declare_parameter<int>("pattern_rows", 6);

    // size (mm) in config; we convert to meters internally
    square_size_mm_ = declare_parameter<double>("square_size_mm", 25.0);
    center_distance_mm_ = declare_parameter<double>("center_distance_mm", 20.0);

    // options
    show_debug_ = declare_parameter<bool>("show_debug", true);
    min_samples_ = declare_parameter<int>("min_samples", 20);
    tf_timeout_ms_ = declare_parameter<int>("tf_timeout_ms", 50);
    auto_save_enabled_ = declare_parameter<bool>("auto_save_enabled", false);

    // output
    output_yaml_ = declare_parameter<std::string>("output_yaml", "/tmp/handeye_result.yaml");

    // sync subs
    img_sub_.subscribe(this, image_topic_, rmw_qos_profile_sensor_data);
    info_sub_.subscribe(this, camera_info_topic_, rmw_qos_profile_sensor_data);

    using SyncPolicy = message_filters::sync_policies::ApproximateTime<
      sensor_msgs::msg::Image, sensor_msgs::msg::CameraInfo>;
    sync_ = std::make_shared<message_filters::Synchronizer<SyncPolicy>>(
      SyncPolicy(10), img_sub_, info_sub_);
    sync_->registerCallback(
      std::bind(&HandEyeTfNode::callback, this, std::placeholders::_1, std::placeholders::_2));

    // Start GUI thread
    gui_thread_ = std::thread(&HandEyeTfNode::gui_loop, this);

    RCLCPP_INFO(get_logger(), "HandEyeTfNode started. GUI controls:");
    RCLCPP_INFO(get_logger(), "  - SPACE: Save current frame");
    RCLCPP_INFO(get_logger(), "  - 'c': Calibrate and save result");
    RCLCPP_INFO(get_logger(), "  - 'r': Reset all samples");
    RCLCPP_INFO(get_logger(), "  - 'ESC': Exit");
  }

  ~HandEyeTfNode() {
    should_exit_ = true;
    if (gui_thread_.joinable()) {
      gui_thread_.join();
    }
    cv::destroyAllWindows();
  }

private:
  void callback(const sensor_msgs::msg::Image::ConstSharedPtr & img_msg,
                const sensor_msgs::msg::CameraInfo::ConstSharedPtr & info_msg)
  {
    if (calibrated_) return;

    // Convert image
    cv::Mat img;
    try {
      img = cv_bridge::toCvShare(img_msg, "bgr8")->image;
    } catch (const std::exception & e) {
      RCLCPP_WARN(get_logger(), "cv_bridge failed: %s", e.what());
      return;
    }

    {
      std::lock_guard<std::mutex> lock(display_mutex_);
      current_img_ = img.clone();
      current_img_msg_ = img_msg;
      current_info_msg_ = info_msg;
    }

    // Perform detection asynchronously to avoid blocking the callback
    if (!detection_in_progress_.exchange(true, std::memory_order_release)) {
      // Only start new detection if previous one finished
      std::thread(&HandEyeTfNode::process_frame, this, img, info_msg).detach();
    }
  }

  void process_frame(const cv::Mat & img, 
                     const sensor_msgs::msg::CameraInfo::ConstSharedPtr & info_msg)
  {
    if (calibrated_) return;

    // camera intrinsics
    cv::Matx33d K(
      info_msg->k[0], info_msg->k[1], info_msg->k[2],
      info_msg->k[3], info_msg->k[4], info_msg->k[5],
      info_msg->k[6], info_msg->k[7], info_msg->k[8]);

    cv::Mat dist(1, static_cast<int>(info_msg->d.size()), CV_64F);
    for (size_t i = 0; i < info_msg->d.size(); ++i) 
      dist.at<double>(0, (int)i) = info_msg->d[i];

    // detect target with timeout protection
    const cv::Size pattern_size(pattern_cols_, pattern_rows_);
    bool ok = false;
    std::vector<cv::Point2f> pts2d;

    // Use smaller image for faster detection
    cv::Mat img_small;
    double scale = 1.0;
    if (img.cols > 1920) {
      scale = 1920.0 / img.cols;
      cv::resize(img, img_small, cv::Size(), scale, scale, cv::INTER_LINEAR);
    } else {
      img_small = img.clone();
    }

    if (target_type_ == "chessboard") {
      ok = cv::findChessboardCorners(img_small, pattern_size, pts2d);
      if (ok) {
        // Scale back to original coordinates
        if (scale < 1.0) {
          for (auto & pt : pts2d) {
            pt.x /= scale;
            pt.y /= scale;
          }
        }
        
        cv::Mat gray;
        cv::cvtColor(img, gray, cv::COLOR_BGR2GRAY);
        cv::cornerSubPix(
          gray, pts2d, cv::Size(11,11), cv::Size(-1,-1),
          cv::TermCriteria(cv::TermCriteria::EPS + cv::TermCriteria::MAX_ITER, 30, 0.01));
      }
    } else { // circles
      ok = cv::findCirclesGrid(img_small, pattern_size, pts2d);
      if (ok && scale < 1.0) {
        for (auto & pt : pts2d) {
          pt.x /= scale;
          pt.y /= scale;
        }
      }
    }

    {
      std::lock_guard<std::mutex> lock(display_mutex_);
      last_detection_ok_ = ok;
      last_pts2d_ = pts2d;
    }

    if (!ok) {
      detection_in_progress_.store(false, std::memory_order_release);
      return;
    }

    // Don't log detection if we're already calibrated or calibrating
    {
      RCLCPP_INFO(get_logger(), "[DETECT] About to acquire samples_mutex_");
      std::lock_guard<std::mutex> lock(samples_mutex_);
      RCLCPP_INFO(get_logger(), "[DETECT] Got samples_mutex_");
      if (calibrated_) {
        RCLCPP_INFO(get_logger(), "[DETECT] Already calibrated, returning");
        detection_in_progress_.store(false, std::memory_order_release);
        return;
      }
    }

    if (calibration_in_progress_.load(std::memory_order_acquire)) {
      // Don't log during calibration, just silently return
      detection_in_progress_.store(false, std::memory_order_release);
      return;
    }

    RCLCPP_INFO(get_logger(), "Target detected. [%zu/%d samples]", rvecs_.size(), min_samples_);

    detection_in_progress_.store(false, std::memory_order_release);
  }

  void do_calibrate_and_save()
  {
    RCLCPP_INFO(get_logger(), "[CALIB] Setting calibration_in_progress=true");
    calibration_in_progress_.store(true, std::memory_order_release);
    RCLCPP_INFO(get_logger(), "[CALIB] Starting calibration in background thread...");
    
    // Wait a bit for any in-progress detection to finish
    RCLCPP_INFO(get_logger(), "[CALIB] Waiting for detection threads to finish...");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    RCLCPP_INFO(get_logger(), "[CALIB] Detection threads should be done now");
    
    // Copy data under lock
    std::vector<cv::Mat> rvecs, tvecs;
    std::vector<cv::Mat> R_world2gimbal_list, t_world2gimbal_list;
    std::string world_frame, gimbal_frame, camera_frame, board_frame;
    std::string target_type;
    int pattern_cols, pattern_rows;
    double square_size_mm, center_distance_mm;
    std::string output_yaml;
    
    RCLCPP_INFO(get_logger(), "[CALIB] About to acquire samples_mutex_...");
    {
      std::lock_guard<std::mutex> lock(samples_mutex_);
      RCLCPP_INFO(get_logger(), "[CALIB] Got samples_mutex_, copying data...");
      rvecs = rvecs_;
      tvecs = tvecs_;
      R_world2gimbal_list = R_world2gimbal_list_;
      t_world2gimbal_list = t_world2gimbal_list_;
      world_frame = world_frame_;
      gimbal_frame = gimbal_frame_;
      camera_frame = camera_frame_;
      board_frame = board_frame_;
      target_type = target_type_;
      pattern_cols = pattern_cols_;
      pattern_rows = pattern_rows_;
      square_size_mm = square_size_mm_;
      center_distance_mm = center_distance_mm_;
      output_yaml = output_yaml_;
    }
    RCLCPP_INFO(get_logger(), "[CALIB] Released samples_mutex_ after copying data");
    
    RCLCPP_INFO(get_logger(), "[CALIB] Data copied, launching background thread with %zu samples", rvecs.size());
    
    // Perform calibration outside of lock in background thread
    std::thread([this, rvecs, tvecs, R_world2gimbal_list, t_world2gimbal_list,
                 world_frame, gimbal_frame, camera_frame, board_frame,
                 target_type, pattern_cols, pattern_rows, 
                 square_size_mm, center_distance_mm, output_yaml]() {
      
      cv::Mat R_gimbal2camera, t_gimbal2camera;
      cv::Mat R_world2board, t_world2board;

      RCLCPP_INFO(get_logger(), "[CALIB] Calibration thread started, calling calibrateRobotWorldHandEye with %zu samples...", rvecs.size());
      
      try {
        cv::calibrateRobotWorldHandEye(
          rvecs, tvecs,
          R_world2gimbal_list, t_world2gimbal_list,
          R_world2board, t_world2board,
          R_gimbal2camera, t_gimbal2camera);
        RCLCPP_INFO(get_logger(), "[CALIB] calibrateRobotWorldHandEye completed successfully");
      } catch (const std::exception & e) {
        RCLCPP_ERROR(get_logger(), "[CALIB] calibrateRobotWorldHandEye exception: %s", e.what());
        calibration_in_progress_.store(false, std::memory_order_release);
        return;
      }

      RCLCPP_INFO(get_logger(), "[CALIB] Calibration computation complete, writing results...");

      // invert to camera->gimbal and board->world
      cv::Mat R_camera2gimbal = R_gimbal2camera.t();
      cv::Mat t_camera2gimbal = -R_camera2gimbal * t_gimbal2camera;

      cv::Mat R_board2world = R_world2board.t();
      cv::Mat t_board2world = -R_board2world * t_world2board;

      auto mat_to_vec9 = [](const cv::Mat & R){
        std::vector<double> v;
        v.reserve(9);
        for (int i = 0; i < 3; ++i)
          for (int j = 0; j < 3; ++j)
            v.push_back(R.at<double>(i,j));
        return v;
      };
      auto mat_to_vec3 = [](const cv::Mat & t){
        return std::vector<double>{t.at<double>(0), t.at<double>(1), t.at<double>(2)};
      };

      YAML::Emitter out;
      out << YAML::BeginMap;

      out << YAML::Key << "frames" << YAML::Value << YAML::BeginMap;
      out << YAML::Key << "world" << YAML::Value << world_frame;
      out << YAML::Key << "gimbal" << YAML::Value << gimbal_frame;
      out << YAML::Key << "camera" << YAML::Value << camera_frame;
      out << YAML::Key << "board" << YAML::Value << board_frame;
      out << YAML::EndMap;

      out << YAML::Key << "target" << YAML::Value << YAML::BeginMap;
      out << YAML::Key << "type" << YAML::Value << target_type;
      out << YAML::Key << "pattern_cols" << YAML::Value << pattern_cols;
      out << YAML::Key << "pattern_rows" << YAML::Value << pattern_rows;
      if (target_type == "chessboard")
        out << YAML::Key << "square_size_mm" << YAML::Value << square_size_mm;
      else
        out << YAML::Key << "center_distance_mm" << YAML::Value << center_distance_mm;
      out << YAML::EndMap;

      out << YAML::Key << "result" << YAML::Value << YAML::BeginMap;
      out << YAML::Key << "R_camera2gimbal" << YAML::Value << YAML::Flow << mat_to_vec9(R_camera2gimbal);
      out << YAML::Key << "t_camera2gimbal_m" << YAML::Value << YAML::Flow << mat_to_vec3(t_camera2gimbal);
      out << YAML::Key << "R_board2world" << YAML::Value << YAML::Flow << mat_to_vec9(R_board2world);
      out << YAML::Key << "t_board2world_m" << YAML::Value << YAML::Flow << mat_to_vec3(t_board2world);
      out << YAML::EndMap;

      out << YAML::Key << "notes" << YAML::Value << YAML::BeginMap;
      out << YAML::Key << "samples_used" << YAML::Value << (int)rvecs.size();
      out << YAML::EndMap;

      out << YAML::EndMap;

      std::ofstream f(output_yaml);
      f << out.c_str() << std::endl;
      f.close();

      {
        std::lock_guard<std::mutex> lock(samples_mutex_);
        calibrated_ = true;
      }
      
      RCLCPP_INFO(get_logger(), "[CALIB] Setting calibration_in_progress=false");
      calibration_in_progress_.store(false, std::memory_order_release);
      RCLCPP_INFO(get_logger(), "[CALIB] ===== Calibration DONE ===== Saved to: %s", output_yaml.c_str());
    }).detach();
  }

  bool save_current_sample()
  {
    if (calibrated_) {
      RCLCPP_WARN(get_logger(), "Already calibrated, cannot add more samples.");
      return false;
    }

    auto img_msg = current_img_msg_;
    auto info_msg = current_info_msg_;

    if (!img_msg || !info_msg) {
      RCLCPP_WARN(get_logger(), "No image data available yet.");
      return false;
    }

    if (!last_detection_ok_) {
      RCLCPP_WARN(get_logger(), "Target not detected in current frame.");
      return false;
    }

    // camera intrinsics
    cv::Matx33d K(
      info_msg->k[0], info_msg->k[1], info_msg->k[2],
      info_msg->k[3], info_msg->k[4], info_msg->k[5],
      info_msg->k[6], info_msg->k[7], info_msg->k[8]);

    cv::Mat dist(1, static_cast<int>(info_msg->d.size()), CV_64F);
    for (size_t i = 0; i < info_msg->d.size(); ++i)
      dist.at<double>(0, (int)i) = info_msg->d[i];

    // TF lookup world->gimbal at image timestamp
    geometry_msgs::msg::TransformStamped tf_w_g;
    try {
      tf_w_g = tf_buffer_.lookupTransform(
        world_frame_, gimbal_frame_,
        img_msg->header.stamp,
        rclcpp::Duration::from_nanoseconds((int64_t)tf_timeout_ms_ * 1000000LL));
    } catch (const std::exception & e) {
      RCLCPP_WARN(get_logger(), "TF lookup failed (%s->%s): %s",
                  world_frame_.c_str(), gimbal_frame_.c_str(), e.what());
      return false;
    }

    Eigen::Quaterniond q_w_g(
      tf_w_g.transform.rotation.w,
      tf_w_g.transform.rotation.x,
      tf_w_g.transform.rotation.y,
      tf_w_g.transform.rotation.z);
    Eigen::Matrix3d R_w_g = q_w_g.toRotationMatrix();
    Eigen::Vector3d t_w_g(
      tf_w_g.transform.translation.x,
      tf_w_g.transform.translation.y,
      tf_w_g.transform.translation.z);

    cv::Mat R_world2gimbal_cv;
    cv::eigen2cv(R_w_g, R_world2gimbal_cv);
    cv::Mat t_world2gimbal_cv = (cv::Mat_<double>(3,1) << t_w_g.x(), t_w_g.y(), t_w_g.z());

    // object points in meters
    const double square_size_m = square_size_mm_ / 1000.0;
    const double center_dist_m = center_distance_mm_ / 1000.0;

    std::vector<cv::Point3f> obj;
    if (target_type_ == "chessboard")
      obj = make_object_points_chessboard_m(pattern_cols_, pattern_rows_, square_size_m);
    else
      obj = make_object_points_circles_m(pattern_cols_, pattern_rows_, center_dist_m);

    // PnP: board(object)->camera
    cv::Mat rvec, tvec;
    bool pnp_ok = cv::solvePnP(obj, last_pts2d_, K, dist, rvec, tvec, false, cv::SOLVEPNP_ITERATIVE);
    if (!pnp_ok) {
      RCLCPP_WARN(get_logger(), "solvePnP failed.");
      return false;
    }

    // collect under lock
    {
      std::lock_guard<std::mutex> lock(samples_mutex_);
      rvecs_.push_back(rvec);
      tvecs_.push_back(tvec);
      R_world2gimbal_list_.push_back(R_world2gimbal_cv);
      t_world2gimbal_list_.push_back(t_world2gimbal_cv);

      RCLCPP_INFO(get_logger(), "Sample %zu saved. [%zu/%d total samples]", 
                  rvecs_.size(), rvecs_.size(), min_samples_);

      if ((int)rvecs_.size() >= min_samples_ && auto_save_enabled_) {
        do_calibrate_and_save();
        return true;
      }
    }

    return true;
  }

  void gui_loop()
  {
    const std::string window_name = "HandEye Calibration";
    if (show_debug_) {
      cv::namedWindow(window_name, cv::WINDOW_AUTOSIZE);
      cv::setMouseCallback(window_name, mouse_callback);
    }

    while (!should_exit_ && rclcpp::ok()) {
      {
        std::lock_guard<std::mutex> lock(display_mutex_);
        if (!current_img_.empty()) {
          cv::Mat vis = current_img_.clone();

          // Draw detection result
          if (last_detection_ok_ && !last_pts2d_.empty()) {
            const cv::Size pattern_size(pattern_cols_, pattern_rows_);
            cv::drawChessboardCorners(vis, pattern_size, last_pts2d_, true);
            cv::putText(vis, "DETECTED", cv::Point(20, 40),
                       cv::FONT_HERSHEY_SIMPLEX, 1.2, cv::Scalar(0, 255, 0), 2);
          } else {
            cv::putText(vis, "NOT DETECTED", cv::Point(20, 40),
                       cv::FONT_HERSHEY_SIMPLEX, 1.2, cv::Scalar(0, 0, 255), 2);
          }

          // Draw sample counter
          std::string counter_text = "Samples: " + std::to_string(rvecs_.size()) + 
                                    "/" + std::to_string(min_samples_);
          cv::putText(vis, counter_text, cv::Point(20, 80),
                     cv::FONT_HERSHEY_SIMPLEX, 1.0, cv::Scalar(255, 255, 255), 2);

          // Draw instructions
          cv::putText(vis, "SPACE:Save  C:Calib  R:Reset  ESC:Exit", cv::Point(20, vis.rows - 20),
                     cv::FONT_HERSHEY_SIMPLEX, 0.6, cv::Scalar(200, 200, 200), 1);

          if (show_debug_) {
            cv::imshow(window_name, vis);
          }
        }
      }

      // Handle keyboard input
      int key = cv::waitKey(30) & 0xFF;
      if (key == 27) { // ESC
        RCLCPP_INFO(get_logger(), "Exit requested.");
        should_exit_ = true;
      } else if (key == ' ') { // SPACE - Save
        RCLCPP_INFO(get_logger(), "Save key pressed.");
        save_current_sample();
      } else if (key == 'c' || key == 'C') { // C - Calibrate
        RCLCPP_INFO(get_logger(), "Calibrate key pressed.");
        
        // Check sample count, but DON'T call do_calibrate_and_save inside the lock!
        bool can_calibrate = false;
        {
          std::lock_guard<std::mutex> lock(samples_mutex_);
          can_calibrate = (int)rvecs_.size() >= min_samples_;
          if (!can_calibrate) {
            RCLCPP_WARN(get_logger(), "Need at least %d samples, have %zu.",
                       min_samples_, rvecs_.size());
          }
        }
        
        // Call calibration outside of lock!
        if (can_calibrate) {
          do_calibrate_and_save();
        }
      } else if (key == 'r' || key == 'R') { // R - Reset
        RCLCPP_INFO(get_logger(), "Reset key pressed.");
        {
          std::lock_guard<std::mutex> lock(samples_mutex_);
          rvecs_.clear();
          tvecs_.clear();
          R_world2gimbal_list_.clear();
          t_world2gimbal_list_.clear();
          calibrated_ = false;
          RCLCPP_INFO(get_logger(), "All samples cleared.");
        }
      }

      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    if (show_debug_) {
      cv::destroyWindow(window_name);
    }
  }

private:
  // params
  std::string image_topic_, camera_info_topic_;
  std::string world_frame_, gimbal_frame_, camera_frame_, board_frame_;
  std::string target_type_;
  int pattern_cols_{9}, pattern_rows_{6};
  double square_size_mm_{25.0};
  double center_distance_mm_{20.0};
  bool show_debug_{true};
  int min_samples_{20};
  int tf_timeout_ms_{50};
  bool auto_save_enabled_{false};
  std::string output_yaml_;

  // tf
  tf2_ros::Buffer tf_buffer_;
  tf2_ros::TransformListener tf_listener_;

  // sync subs
  message_filters::Subscriber<sensor_msgs::msg::Image> img_sub_;
  message_filters::Subscriber<sensor_msgs::msg::CameraInfo> info_sub_;
  std::shared_ptr<message_filters::Synchronizer<
    message_filters::sync_policies::ApproximateTime<
      sensor_msgs::msg::Image, sensor_msgs::msg::CameraInfo>>> sync_;

  // samples
  std::vector<cv::Mat> rvecs_, tvecs_;
  std::vector<cv::Mat> R_world2gimbal_list_, t_world2gimbal_list_;
  bool calibrated_{false};
  std::atomic<bool> calibration_in_progress_{false};

  // Display and threading
  std::thread gui_thread_;
  std::atomic<bool> should_exit_{false};
  std::mutex display_mutex_;
  std::mutex samples_mutex_;
  std::atomic<bool> detection_in_progress_{false};

  // Current frame data
  cv::Mat current_img_;
  sensor_msgs::msg::Image::ConstSharedPtr current_img_msg_;
  sensor_msgs::msg::CameraInfo::ConstSharedPtr current_info_msg_;
  bool last_detection_ok_{false};
  std::vector<cv::Point2f> last_pts2d_;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<HandEyeTfNode>());
  rclcpp::shutdown();
  return 0;
}
