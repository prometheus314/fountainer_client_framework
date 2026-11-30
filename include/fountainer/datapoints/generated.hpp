// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Generated datapoint catalog (IDs, descriptor table, typed dp:: constants).
// GENERATED — DO NOT EDIT BY HAND.
// Source:  dp_list.def
// Overlay: tools/client_poll_policy.json (client poll policy)
// Regenerate: python3 tools/generate_datapoints.py --dp-list <path>
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

#include <fountainer/datapoints/datapoint.hpp>

namespace fountainer {

// Changes as soon as a datapoint is added, removed or changes its
// type/access/value range (UI annotations do not count).
inline constexpr std::string_view kDatapointSchemaHash = "7fcc8dd5a30c3569e6853cabe858011e";
inline constexpr std::size_t kDatapointCount = 139;

inline constexpr double kDatapointUnbounded =
    std::numeric_limits<double>::quiet_NaN();

// Stable order == order in dp_list.def == index in the descriptor
// table. Do NOT use as a persistent key — that is what the wire name
// is for.
enum class DatapointId : std::uint16_t {
    Device_Serial_Number = 0,
    Device_HW_Version = 1,
    Device_SW_Version = 2,
    Device_Build_Version = 3,
    System_Temperature = 4,
    System_Utilization = 5,
    System_Memory_Free = 6,
    System_Min_Memory_Free = 7,
    System_Largest_Free_Block = 8,
    System_Flash_Free = 9,
    System_RSSI = 10,
    System_Uptime = 11,
    System_Min_Stack_Free = 12,
    System_Reconnect_Count = 13,
    System_Reset_Reason = 14,
    System_Power_Mode = 15,
    System_Event_Drops = 16,
    Net_Link_Score = 17,
    Net_Link_State = 18,
    Net_Session_Drops = 19,
    Net_Send_Fail_Count = 20,
    Net_Offline_Seconds = 21,
    Net_Last_Offline_S = 22,
    Fon_Current_Pressure = 23,
    Fon_Sensor_Voltage_mV = 24,
    Fon_Current_State = 25,
    Fon_Relay_Output = 26,
    Fon_Run_Time = 27,
    Fon_Cycles_Total = 28,
    Fon_Remaining_Time = 29,
    Fon_Pressure_Filtered = 30,
    Fon_Pressure_Slope = 31,
    Fon_Demand_State = 32,
    Fon_Anomaly_Score = 33,
    Fon_Event_Duration = 34,
    Fon_Est_Flow_L_Min = 35,
    Fon_Est_Volume_Total = 36,
    Fon_Fault_Code = 37,
    Fon_Starts_Per_Hour = 38,
    Fon_Sensor_Err_Count = 39,
    Fon_Sensor_Noise_mV = 40,
    Fon_Fault_Ack = 41,
    Fon_Pump_Command = 42,
    Fon_Event_Label = 43,
    Fon_Pressure_Manual = 44,
    Fon_Pressure_Value = 45,
    Fon_Min_Pressure = 46,
    Fon_Max_Pressure = 47,
    Fon_Alert_High_Pressure = 48,
    Fon_Alert_Low_Pressure = 49,
    Fon_Min_On_Time = 50,
    Fon_Max_On_Time = 51,
    Fon_Dry_Run_Detect_Time = 52,
    Fon_Dry_Run_Min_Rise = 53,
    Fon_Check_Valve_Timeout = 54,
    Fon_Pressure_Drop_Rate = 55,
    Fon_Report_Interval = 56,
    Fon_Sensor_Offset = 57,
    Fon_Sensor_Scale = 58,
    Fon_Sensor_Range_Bar = 59,
    Fon_Min_Off_Time = 60,
    Fon_Filter_Alpha = 61,
    Fon_Stable_Slope = 62,
    Fon_Max_Starts_Per_Hour = 63,
    Fon_Hand_Min_Pressure = 64,
    Fon_Hand_Max_Pressure = 65,
    Fon_Tank_Min_Pressure = 66,
    Fon_Tank_Max_Pressure = 67,
    Fon_Hand_Max_Duration = 68,
    Fon_Tank_Max_Duration = 69,
    Fon_Unknown_Max_Duration = 70,
    Fon_Flow_K_Hand = 71,
    Fon_Flow_K_Tank = 72,
    Network_SSID = 73,
    Network_Password = 74,
    Network_Server = 75,
    Network_Server_Port = 76,
    Network_DHCP = 77,
    Network_IP_Address = 78,
    Network_Subnetmask = 79,
    Network_Gateway = 80,
    Net_PS_Override = 81,
    Backup_DHCP = 82,
    Backup_IP_Address = 83,
    Backup_Subnetmask = 84,
    Backup_Gateway = 85,
    Backup_Server = 86,
    Backup_Server_Port = 87,
    Backup_SSID = 88,
    Backup_Password = 89,
    Log_Enabled = 90,
    Log_Runtime_Level = 91,
    Log_Flash_Level = 92,
    Network_Save = 93,
    Network_Trial_State = 94,
    Log_Next_Seq = 95,
    Log_Dropped = 96,
    Log_Dropped_Flash = 97,
    Log_Prev_Boot_Available = 98,
    Log_Command = 99,
    Pressure_Hist_Next_Seq = 100,
    Pressure_Hist_Overwritten = 101,
    Pressure_Hist_Highwater = 102,
    Can_Enabled = 103,
    Can_Node_Id = 104,
    Can_Bitrate = 105,
    Can_Heartbeat_Ms = 106,
    Can_Loopback = 107,
    Can_Master_Timeout_Ms = 108,
    Can_Master_Active = 109,
    Can_Master_Age_S = 110,
    Can_Nmt_State = 111,
    Can_Sdo_Count = 112,
    Can_Pdo_Tx_Count = 113,
    Can_Pdo_Rx_Count = 114,
    Can_Emcy_Count = 115,
    Can_State = 116,
    Can_Rx_Frames = 117,
    Can_Tx_Frames = 118,
    Can_Bus_Errors = 119,
    Can_Bus_Off_Count = 120,
    System_WD_Last_Channel = 121,
    System_WD_Last_Checkpoint = 122,
    System_WD_Reboot_Count = 123,
    Script_Command = 124,
    Script_State = 125,
    Script_Size = 126,
    Script_CRC = 127,
    Script_Error = 128,
    Script_Autostart = 129,
    Web_Enabled = 130,
    Web_User = 131,
    Web_Password = 132,
    Web_Auth_Failures = 133,
    Script_Tick_Count = 134,
    Script_Tick_Max_Ms = 135,
    Script_Mem_Free = 136,
    Script_Mem_Min_Free = 137,
    Script_Stack_Free = 138,
};

inline constexpr std::array<DatapointDescriptor, kDatapointCount>
    kDatapointDescriptors = {{
        // [  0] Device_Serial_Number
        {0, "Device_Serial_Number", DatapointType::U64, Access::ReadOnly, Persistence::Static, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::OnConnect},
        // [  1] Device_HW_Version
        {1, "Device_HW_Version", DatapointType::Str, Access::ReadOnly, Persistence::Static, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::OnConnect},
        // [  2] Device_SW_Version
        {2, "Device_SW_Version", DatapointType::Str, Access::ReadOnly, Persistence::Static, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::OnConnect},
        // [  3] Device_Build_Version
        {3, "Device_Build_Version", DatapointType::U64, Access::ReadOnly, Persistence::Static, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", "datetime"}, PollClass::OnConnect},
        // [  4] System_Temperature
        {4, "System_Temperature", DatapointType::F32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"°C", 1, 1.0, "", ""}, PollClass::Status},
        // [  5] System_Utilization
        {5, "System_Utilization", DatapointType::U8, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"%", -1, 0.0, "", ""}, PollClass::Status},
        // [  6] System_Memory_Free
        {6, "System_Memory_Free", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"B", -1, 0.0, "", ""}, PollClass::Status},
        // [  7] System_Min_Memory_Free
        {7, "System_Min_Memory_Free", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"B", -1, 0.0, "", ""}, PollClass::Status},
        // [  8] System_Largest_Free_Block
        {8, "System_Largest_Free_Block", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"B", -1, 0.0, "", ""}, PollClass::Status},
        // [  9] System_Flash_Free
        {9, "System_Flash_Free", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"B", -1, 0.0, "", ""}, PollClass::Status},
        // [ 10] System_RSSI
        {10, "System_RSSI", DatapointType::I8, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"dBm", -1, 0.0, "", ""}, PollClass::Status},
        // [ 11] System_Uptime
        {11, "System_Uptime", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"s", -1, 0.0, "", ""}, PollClass::Status},
        // [ 12] System_Min_Stack_Free
        {12, "System_Min_Stack_Free", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"B", -1, 0.0, "", ""}, PollClass::Status},
        // [ 13] System_Reconnect_Count
        {13, "System_Reconnect_Count", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 14] System_Reset_Reason
        {14, "System_Reset_Reason", DatapointType::Enum, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "reset", ""}, PollClass::Status},
        // [ 15] System_Power_Mode
        {15, "System_Power_Mode", DatapointType::U8, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "power", ""}, PollClass::Status},
        // [ 16] System_Event_Drops
        {16, "System_Event_Drops", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 17] Net_Link_Score
        {17, "Net_Link_Score", DatapointType::U8, Access::ReadOnly, Persistence::Volatile, 0, 100.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 18] Net_Link_State
        {18, "Net_Link_State", DatapointType::U8, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "linkstate", ""}, PollClass::Status},
        // [ 19] Net_Session_Drops
        {19, "Net_Session_Drops", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 20] Net_Send_Fail_Count
        {20, "Net_Send_Fail_Count", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 21] Net_Offline_Seconds
        {21, "Net_Offline_Seconds", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"s", -1, 0.0, "", ""}, PollClass::Status},
        // [ 22] Net_Last_Offline_S
        {22, "Net_Last_Offline_S", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"s", -1, 0.0, "", ""}, PollClass::Status},
        // [ 23] Fon_Current_Pressure
        {23, "Fon_Current_Pressure", DatapointType::F32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"bar", 2, 0.05, "", ""}, PollClass::Realtime},
        // [ 24] Fon_Sensor_Voltage_mV
        {24, "Fon_Sensor_Voltage_mV", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"mV", -1, 0.0, "", ""}, PollClass::Status},
        // [ 25] Fon_Current_State
        {25, "Fon_Current_State", DatapointType::Enum, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "state", ""}, PollClass::Realtime},
        // [ 26] Fon_Relay_Output
        {26, "Fon_Relay_Output", DatapointType::Bool, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "onoff", ""}, PollClass::Realtime},
        // [ 27] Fon_Run_Time
        {27, "Fon_Run_Time", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"s", -1, 0.0, "", ""}, PollClass::Realtime},
        // [ 28] Fon_Cycles_Total
        {28, "Fon_Cycles_Total", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 29] Fon_Remaining_Time
        {29, "Fon_Remaining_Time", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"s", -1, 0.0, "", ""}, PollClass::Realtime},
        // [ 30] Fon_Pressure_Filtered
        {30, "Fon_Pressure_Filtered", DatapointType::F32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"bar", 2, 0.05, "", ""}, PollClass::Realtime},
        // [ 31] Fon_Pressure_Slope
        {31, "Fon_Pressure_Slope", DatapointType::F32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"bar/s", 3, 0.01, "", ""}, PollClass::Realtime},
        // [ 32] Fon_Demand_State
        {32, "Fon_Demand_State", DatapointType::Enum, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "demand", ""}, PollClass::Realtime},
        // [ 33] Fon_Anomaly_Score
        {33, "Fon_Anomaly_Score", DatapointType::U16, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 34] Fon_Event_Duration
        {34, "Fon_Event_Duration", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"s", -1, 0.0, "", ""}, PollClass::Status},
        // [ 35] Fon_Est_Flow_L_Min
        {35, "Fon_Est_Flow_L_Min", DatapointType::F32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"l/min", 1, 0.1, "", ""}, PollClass::Status},
        // [ 36] Fon_Est_Volume_Total
        {36, "Fon_Est_Volume_Total", DatapointType::F32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"l", 1, 0.5, "", ""}, PollClass::Status},
        // [ 37] Fon_Fault_Code
        {37, "Fon_Fault_Code", DatapointType::U8, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "fault", ""}, PollClass::Realtime},
        // [ 38] Fon_Starts_Per_Hour
        {38, "Fon_Starts_Per_Hour", DatapointType::U8, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"/h", -1, 0.0, "", ""}, PollClass::Status},
        // [ 39] Fon_Sensor_Err_Count
        {39, "Fon_Sensor_Err_Count", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 40] Fon_Sensor_Noise_mV
        {40, "Fon_Sensor_Noise_mV", DatapointType::U16, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"mV", -1, 0.0, "", ""}, PollClass::Status},
        // [ 41] Fon_Fault_Ack
        {41, "Fon_Fault_Ack", DatapointType::U8, Access::ReadWrite, Persistence::Volatile, 0, 0.0, 0.0, 1.0, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 42] Fon_Pump_Command
        {42, "Fon_Pump_Command", DatapointType::U8, Access::ReadWrite, Persistence::Volatile, 0, 0.0, 0.0, 5.0, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 43] Fon_Event_Label
        {43, "Fon_Event_Label", DatapointType::U8, Access::ReadWrite, Persistence::Volatile, 0, 0.0, 0.0, 7.0, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 44] Fon_Pressure_Manual
        {44, "Fon_Pressure_Manual", DatapointType::Bool, Access::ReadWrite, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "onoff", ""}, PollClass::Realtime},
        // [ 45] Fon_Pressure_Value
        {45, "Fon_Pressure_Value", DatapointType::F32, Access::ReadWrite, Persistence::Volatile, 0, 0.0, 0.0, 100.0, {"bar", 2, 0.05, "", ""}, PollClass::Realtime},
        // [ 46] Fon_Min_Pressure
        {46, "Fon_Min_Pressure", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 101, 2.0, 0.0, 10.0, {"bar", 2, 0.0, "", ""}, PollClass::Config},
        // [ 47] Fon_Max_Pressure
        {47, "Fon_Max_Pressure", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 102, 3.5, 0.0, 10.0, {"bar", 2, 0.0, "", ""}, PollClass::Config},
        // [ 48] Fon_Alert_High_Pressure
        {48, "Fon_Alert_High_Pressure", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 103, 4.5, 0.0, 12.0, {"bar", 2, 0.0, "", ""}, PollClass::Config},
        // [ 49] Fon_Alert_Low_Pressure
        {49, "Fon_Alert_Low_Pressure", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 104, 0.3, 0.0, 10.0, {"bar", 2, 0.0, "", ""}, PollClass::Config},
        // [ 50] Fon_Min_On_Time
        {50, "Fon_Min_On_Time", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 105, 30.0, 0.0, 3600.0, {"s", -1, 0.0, "", ""}, PollClass::Config},
        // [ 51] Fon_Max_On_Time
        {51, "Fon_Max_On_Time", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 106, 300.0, 10.0, 65535.0, {"s", -1, 0.0, "", ""}, PollClass::Config},
        // [ 52] Fon_Dry_Run_Detect_Time
        {52, "Fon_Dry_Run_Detect_Time", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 107, 30.0, 1.0, 3600.0, {"s", -1, 0.0, "", ""}, PollClass::Config},
        // [ 53] Fon_Dry_Run_Min_Rise
        {53, "Fon_Dry_Run_Min_Rise", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 108, 100.0, 0.0, 10000.0, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 54] Fon_Check_Valve_Timeout
        {54, "Fon_Check_Valve_Timeout", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 109, 10.0, 1.0, 3600.0, {"s", -1, 0.0, "", ""}, PollClass::Config},
        // [ 55] Fon_Pressure_Drop_Rate
        {55, "Fon_Pressure_Drop_Rate", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 110, 500.0, 0.0, 65535.0, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 56] Fon_Report_Interval
        {56, "Fon_Report_Interval", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 111, 10.0, 1.0, 3600.0, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 57] Fon_Sensor_Offset
        {57, "Fon_Sensor_Offset", DatapointType::I16, Access::ReadWrite, Persistence::Nvs, 112, 0.0, -5000.0, 5000.0, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 58] Fon_Sensor_Scale
        {58, "Fon_Sensor_Scale", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 113, 1.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 59] Fon_Sensor_Range_Bar
        {59, "Fon_Sensor_Range_Bar", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 114, 34.47, 0.1, 100.0, {"bar", 2, 0.0, "", ""}, PollClass::Config},
        // [ 60] Fon_Min_Off_Time
        {60, "Fon_Min_Off_Time", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 115, 30.0, 0.0, 3600.0, {"s", -1, 0.0, "", ""}, PollClass::Config},
        // [ 61] Fon_Filter_Alpha
        {61, "Fon_Filter_Alpha", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 116, 0.1, 0.01, 1.0, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 62] Fon_Stable_Slope
        {62, "Fon_Stable_Slope", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 117, 0.02, 0.001, 1.0, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 63] Fon_Max_Starts_Per_Hour
        {63, "Fon_Max_Starts_Per_Hour", DatapointType::U8, Access::ReadWrite, Persistence::Nvs, 118, 10.0, 1.0, 16.0, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 64] Fon_Hand_Min_Pressure
        {64, "Fon_Hand_Min_Pressure", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 119, 1.7, 0.0, 100.0, {"bar", 2, 0.0, "", ""}, PollClass::Config},
        // [ 65] Fon_Hand_Max_Pressure
        {65, "Fon_Hand_Max_Pressure", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 120, 2.0, 0.0, 100.0, {"bar", 2, 0.0, "", ""}, PollClass::Config},
        // [ 66] Fon_Tank_Min_Pressure
        {66, "Fon_Tank_Min_Pressure", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 121, 1.2, 0.0, 100.0, {"bar", 2, 0.0, "", ""}, PollClass::Config},
        // [ 67] Fon_Tank_Max_Pressure
        {67, "Fon_Tank_Max_Pressure", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 122, 1.6, 0.0, 100.0, {"bar", 2, 0.0, "", ""}, PollClass::Config},
        // [ 68] Fon_Hand_Max_Duration
        {68, "Fon_Hand_Max_Duration", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 123, 20.0, 1.0, 1440.0, {"min", -1, 0.0, "", ""}, PollClass::Config},
        // [ 69] Fon_Tank_Max_Duration
        {69, "Fon_Tank_Max_Duration", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 124, 12.0, 1.0, 1440.0, {"min", -1, 0.0, "", ""}, PollClass::Config},
        // [ 70] Fon_Unknown_Max_Duration
        {70, "Fon_Unknown_Max_Duration", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 125, 10.0, 1.0, 1440.0, {"min", -1, 0.0, "", ""}, PollClass::Config},
        // [ 71] Fon_Flow_K_Hand
        {71, "Fon_Flow_K_Hand", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 126, 0.0, 0.0, 1000.0, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 72] Fon_Flow_K_Tank
        {72, "Fon_Flow_K_Tank", DatapointType::F32, Access::ReadWrite, Persistence::Nvs, 127, 0.0, 0.0, 1000.0, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 73] Network_SSID
        {73, "Network_SSID", DatapointType::Str, Access::ReadWrite, Persistence::Nvs, 201, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 74] Network_Password
        {74, "Network_Password", DatapointType::Str, Access::ReadWrite, Persistence::Nvs, 202, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Disabled},
        // [ 75] Network_Server
        {75, "Network_Server", DatapointType::Str, Access::ReadWrite, Persistence::Nvs, 203, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 76] Network_Server_Port
        {76, "Network_Server_Port", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 204, 8443.0, 1.0, 65535.0, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 77] Network_DHCP
        {77, "Network_DHCP", DatapointType::Bool, Access::ReadWrite, Persistence::Nvs, 205, 1.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "dhcp", ""}, PollClass::Config},
        // [ 78] Network_IP_Address
        {78, "Network_IP_Address", DatapointType::Str, Access::ReadWrite, Persistence::Nvs, 206, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 79] Network_Subnetmask
        {79, "Network_Subnetmask", DatapointType::Str, Access::ReadWrite, Persistence::Nvs, 207, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 80] Network_Gateway
        {80, "Network_Gateway", DatapointType::Str, Access::ReadWrite, Persistence::Nvs, 208, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 81] Net_PS_Override
        {81, "Net_PS_Override", DatapointType::U8, Access::ReadWrite, Persistence::Nvs, 210, 0.0, 0.0, 2.0, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 82] Backup_DHCP
        {82, "Backup_DHCP", DatapointType::Bool, Access::ReadOnly, Persistence::Nvs, 301, 1.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "dhcp", ""}, PollClass::Config},
        // [ 83] Backup_IP_Address
        {83, "Backup_IP_Address", DatapointType::Str, Access::ReadOnly, Persistence::Nvs, 302, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 84] Backup_Subnetmask
        {84, "Backup_Subnetmask", DatapointType::Str, Access::ReadOnly, Persistence::Nvs, 303, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 85] Backup_Gateway
        {85, "Backup_Gateway", DatapointType::Str, Access::ReadOnly, Persistence::Nvs, 304, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 86] Backup_Server
        {86, "Backup_Server", DatapointType::Str, Access::ReadOnly, Persistence::Nvs, 305, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 87] Backup_Server_Port
        {87, "Backup_Server_Port", DatapointType::U16, Access::ReadOnly, Persistence::Nvs, 306, 8443.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 88] Backup_SSID
        {88, "Backup_SSID", DatapointType::Str, Access::ReadOnly, Persistence::Nvs, 307, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 89] Backup_Password
        {89, "Backup_Password", DatapointType::Str, Access::ReadOnly, Persistence::Nvs, 308, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Disabled},
        // [ 90] Log_Enabled
        {90, "Log_Enabled", DatapointType::Bool, Access::ReadWrite, Persistence::Nvs, 401, 1.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 91] Log_Runtime_Level
        {91, "Log_Runtime_Level", DatapointType::U8, Access::ReadWrite, Persistence::Nvs, 402, 3.0, 0.0, 5.0, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 92] Log_Flash_Level
        {92, "Log_Flash_Level", DatapointType::U8, Access::ReadWrite, Persistence::Nvs, 403, 2.0, 0.0, 5.0, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [ 93] Network_Save
        {93, "Network_Save", DatapointType::U8, Access::ReadWrite, Persistence::Volatile, 0, 0.0, 0.0, 4.0, {"", -1, 0.0, "", ""}, PollClass::Disabled},
        // [ 94] Network_Trial_State
        {94, "Network_Trial_State", DatapointType::U8, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "trial", ""}, PollClass::Config},
        // [ 95] Log_Next_Seq
        {95, "Log_Next_Seq", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 96] Log_Dropped
        {96, "Log_Dropped", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 97] Log_Dropped_Flash
        {97, "Log_Dropped_Flash", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 98] Log_Prev_Boot_Available
        {98, "Log_Prev_Boot_Available", DatapointType::Bool, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [ 99] Log_Command
        {99, "Log_Command", DatapointType::U8, Access::ReadWrite, Persistence::Volatile, 0, 0.0, 0.0, 3.0, {"", -1, 0.0, "", ""}, PollClass::Disabled},
        // [100] Pressure_Hist_Next_Seq
        {100, "Pressure_Hist_Next_Seq", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [101] Pressure_Hist_Overwritten
        {101, "Pressure_Hist_Overwritten", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [102] Pressure_Hist_Highwater
        {102, "Pressure_Hist_Highwater", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [103] Can_Enabled
        {103, "Can_Enabled", DatapointType::Bool, Access::ReadWrite, Persistence::Nvs, 601, 1.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "onoff", ""}, PollClass::Status},
        // [104] Can_Node_Id
        {104, "Can_Node_Id", DatapointType::U8, Access::ReadWrite, Persistence::Nvs, 602, 3.0, 1.0, 127.0, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [105] Can_Bitrate
        {105, "Can_Bitrate", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 603, 250.0, 10.0, 1000.0, {"kbit/s", -1, 0.0, "", ""}, PollClass::Status},
        // [106] Can_Heartbeat_Ms
        {106, "Can_Heartbeat_Ms", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 604, 1000.0, 0.0, 65535.0, {"ms", -1, 0.0, "", ""}, PollClass::Status},
        // [107] Can_Loopback
        {107, "Can_Loopback", DatapointType::Bool, Access::ReadWrite, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "onoff", ""}, PollClass::Status},
        // [108] Can_Master_Timeout_Ms
        {108, "Can_Master_Timeout_Ms", DatapointType::U16, Access::ReadWrite, Persistence::Nvs, 605, 5000.0, 100.0, 65535.0, {"ms", -1, 0.0, "", ""}, PollClass::Status},
        // [109] Can_Master_Active
        {109, "Can_Master_Active", DatapointType::Bool, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "onoff", ""}, PollClass::Status},
        // [110] Can_Master_Age_S
        {110, "Can_Master_Age_S", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"s", -1, 0.0, "", ""}, PollClass::Status},
        // [111] Can_Nmt_State
        {111, "Can_Nmt_State", DatapointType::U8, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [112] Can_Sdo_Count
        {112, "Can_Sdo_Count", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [113] Can_Pdo_Tx_Count
        {113, "Can_Pdo_Tx_Count", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [114] Can_Pdo_Rx_Count
        {114, "Can_Pdo_Rx_Count", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [115] Can_Emcy_Count
        {115, "Can_Emcy_Count", DatapointType::U16, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [116] Can_State
        {116, "Can_State", DatapointType::Enum, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [117] Can_Rx_Frames
        {117, "Can_Rx_Frames", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [118] Can_Tx_Frames
        {118, "Can_Tx_Frames", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [119] Can_Bus_Errors
        {119, "Can_Bus_Errors", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [120] Can_Bus_Off_Count
        {120, "Can_Bus_Off_Count", DatapointType::U16, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [121] System_WD_Last_Channel
        {121, "System_WD_Last_Channel", DatapointType::U8, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [122] System_WD_Last_Checkpoint
        {122, "System_WD_Last_Checkpoint", DatapointType::U16, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [123] System_WD_Reboot_Count
        {123, "System_WD_Reboot_Count", DatapointType::U8, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [124] Script_Command
        {124, "Script_Command", DatapointType::U8, Access::ReadWrite, Persistence::Volatile, 0, 0.0, 0.0, 4.0, {"", -1, 0.0, "", ""}, PollClass::Disabled},
        // [125] Script_State
        {125, "Script_State", DatapointType::Enum, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "script", ""}, PollClass::Status},
        // [126] Script_Size
        {126, "Script_Size", DatapointType::U16, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"B", -1, 0.0, "", ""}, PollClass::Status},
        // [127] Script_CRC
        {127, "Script_CRC", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [128] Script_Error
        {128, "Script_Error", DatapointType::Str, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [129] Script_Autostart
        {129, "Script_Autostart", DatapointType::Bool, Access::ReadWrite, Persistence::Nvs, 701, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "onoff", ""}, PollClass::Config},
        // [130] Web_Enabled
        {130, "Web_Enabled", DatapointType::Bool, Access::ReadWrite, Persistence::Nvs, 710, 1.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "onoff", ""}, PollClass::Config},
        // [131] Web_User
        {131, "Web_User", DatapointType::Str, Access::ReadWrite, Persistence::Nvs, 711, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Config},
        // [132] Web_Password
        {132, "Web_Password", DatapointType::Str, Access::ReadWrite, Persistence::Nvs, 712, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Disabled},
        // [133] Web_Auth_Failures
        {133, "Web_Auth_Failures", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [134] Script_Tick_Count
        {134, "Script_Tick_Count", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"", -1, 0.0, "", ""}, PollClass::Status},
        // [135] Script_Tick_Max_Ms
        {135, "Script_Tick_Max_Ms", DatapointType::U16, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"ms", -1, 0.0, "", ""}, PollClass::Status},
        // [136] Script_Mem_Free
        {136, "Script_Mem_Free", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"B", -1, 0.0, "", ""}, PollClass::Status},
        // [137] Script_Mem_Min_Free
        {137, "Script_Mem_Min_Free", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"B", -1, 0.0, "", ""}, PollClass::Status},
        // [138] Script_Stack_Free
        {138, "Script_Stack_Free", DatapointType::U32, Access::ReadOnly, Persistence::Volatile, 0, 0.0, kDatapointUnbounded, kDatapointUnbounded, {"B", -1, 0.0, "", ""}, PollClass::Status},
    }};

template <typename T, Access A, Persistence P>
constexpr const DatapointDescriptor&
Datapoint<T, A, P>::descriptor() const noexcept
{
    return kDatapointDescriptors[index];
}

// Typed constants — the default API (concept §10.1).
//   client.datapoints().read(dp::Fon_Current_Pressure)  -> Result<float>
namespace dp {

inline constexpr Datapoint<std::uint64_t, Access::ReadOnly, Persistence::Static>
    Device_Serial_Number{0, "Device_Serial_Number"};
inline constexpr Datapoint<std::string, Access::ReadOnly, Persistence::Static>
    Device_HW_Version{1, "Device_HW_Version"};
inline constexpr Datapoint<std::string, Access::ReadOnly, Persistence::Static>
    Device_SW_Version{2, "Device_SW_Version"};
inline constexpr Datapoint<std::uint64_t, Access::ReadOnly, Persistence::Static>
    Device_Build_Version{3, "Device_Build_Version"};
inline constexpr Datapoint<float, Access::ReadOnly, Persistence::Volatile>
    System_Temperature{4, "System_Temperature"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    System_Utilization{5, "System_Utilization"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    System_Memory_Free{6, "System_Memory_Free"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    System_Min_Memory_Free{7, "System_Min_Memory_Free"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    System_Largest_Free_Block{8, "System_Largest_Free_Block"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    System_Flash_Free{9, "System_Flash_Free"};
inline constexpr Datapoint<std::int8_t, Access::ReadOnly, Persistence::Volatile>
    System_RSSI{10, "System_RSSI"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    System_Uptime{11, "System_Uptime"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    System_Min_Stack_Free{12, "System_Min_Stack_Free"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    System_Reconnect_Count{13, "System_Reconnect_Count"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    System_Reset_Reason{14, "System_Reset_Reason"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    System_Power_Mode{15, "System_Power_Mode"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    System_Event_Drops{16, "System_Event_Drops"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    Net_Link_Score{17, "Net_Link_Score"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    Net_Link_State{18, "Net_Link_State"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Net_Session_Drops{19, "Net_Session_Drops"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Net_Send_Fail_Count{20, "Net_Send_Fail_Count"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Net_Offline_Seconds{21, "Net_Offline_Seconds"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Net_Last_Offline_S{22, "Net_Last_Offline_S"};
inline constexpr Datapoint<float, Access::ReadOnly, Persistence::Volatile>
    Fon_Current_Pressure{23, "Fon_Current_Pressure"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Fon_Sensor_Voltage_mV{24, "Fon_Sensor_Voltage_mV"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    Fon_Current_State{25, "Fon_Current_State"};
inline constexpr Datapoint<bool, Access::ReadOnly, Persistence::Volatile>
    Fon_Relay_Output{26, "Fon_Relay_Output"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Fon_Run_Time{27, "Fon_Run_Time"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Fon_Cycles_Total{28, "Fon_Cycles_Total"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Fon_Remaining_Time{29, "Fon_Remaining_Time"};
inline constexpr Datapoint<float, Access::ReadOnly, Persistence::Volatile>
    Fon_Pressure_Filtered{30, "Fon_Pressure_Filtered"};
inline constexpr Datapoint<float, Access::ReadOnly, Persistence::Volatile>
    Fon_Pressure_Slope{31, "Fon_Pressure_Slope"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    Fon_Demand_State{32, "Fon_Demand_State"};
inline constexpr Datapoint<std::uint16_t, Access::ReadOnly, Persistence::Volatile>
    Fon_Anomaly_Score{33, "Fon_Anomaly_Score"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Fon_Event_Duration{34, "Fon_Event_Duration"};
inline constexpr Datapoint<float, Access::ReadOnly, Persistence::Volatile>
    Fon_Est_Flow_L_Min{35, "Fon_Est_Flow_L_Min"};
inline constexpr Datapoint<float, Access::ReadOnly, Persistence::Volatile>
    Fon_Est_Volume_Total{36, "Fon_Est_Volume_Total"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    Fon_Fault_Code{37, "Fon_Fault_Code"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    Fon_Starts_Per_Hour{38, "Fon_Starts_Per_Hour"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Fon_Sensor_Err_Count{39, "Fon_Sensor_Err_Count"};
inline constexpr Datapoint<std::uint16_t, Access::ReadOnly, Persistence::Volatile>
    Fon_Sensor_Noise_mV{40, "Fon_Sensor_Noise_mV"};
inline constexpr Datapoint<std::uint8_t, Access::ReadWrite, Persistence::Volatile>
    Fon_Fault_Ack{41, "Fon_Fault_Ack"};
inline constexpr Datapoint<std::uint8_t, Access::ReadWrite, Persistence::Volatile>
    Fon_Pump_Command{42, "Fon_Pump_Command"};
inline constexpr Datapoint<std::uint8_t, Access::ReadWrite, Persistence::Volatile>
    Fon_Event_Label{43, "Fon_Event_Label"};
inline constexpr Datapoint<bool, Access::ReadWrite, Persistence::Volatile>
    Fon_Pressure_Manual{44, "Fon_Pressure_Manual"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Volatile>
    Fon_Pressure_Value{45, "Fon_Pressure_Value"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Min_Pressure{46, "Fon_Min_Pressure"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Max_Pressure{47, "Fon_Max_Pressure"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Alert_High_Pressure{48, "Fon_Alert_High_Pressure"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Alert_Low_Pressure{49, "Fon_Alert_Low_Pressure"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Fon_Min_On_Time{50, "Fon_Min_On_Time"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Fon_Max_On_Time{51, "Fon_Max_On_Time"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Fon_Dry_Run_Detect_Time{52, "Fon_Dry_Run_Detect_Time"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Fon_Dry_Run_Min_Rise{53, "Fon_Dry_Run_Min_Rise"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Fon_Check_Valve_Timeout{54, "Fon_Check_Valve_Timeout"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Fon_Pressure_Drop_Rate{55, "Fon_Pressure_Drop_Rate"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Fon_Report_Interval{56, "Fon_Report_Interval"};
inline constexpr Datapoint<std::int16_t, Access::ReadWrite, Persistence::Nvs>
    Fon_Sensor_Offset{57, "Fon_Sensor_Offset"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Sensor_Scale{58, "Fon_Sensor_Scale"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Sensor_Range_Bar{59, "Fon_Sensor_Range_Bar"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Fon_Min_Off_Time{60, "Fon_Min_Off_Time"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Filter_Alpha{61, "Fon_Filter_Alpha"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Stable_Slope{62, "Fon_Stable_Slope"};
inline constexpr Datapoint<std::uint8_t, Access::ReadWrite, Persistence::Nvs>
    Fon_Max_Starts_Per_Hour{63, "Fon_Max_Starts_Per_Hour"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Hand_Min_Pressure{64, "Fon_Hand_Min_Pressure"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Hand_Max_Pressure{65, "Fon_Hand_Max_Pressure"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Tank_Min_Pressure{66, "Fon_Tank_Min_Pressure"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Tank_Max_Pressure{67, "Fon_Tank_Max_Pressure"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Fon_Hand_Max_Duration{68, "Fon_Hand_Max_Duration"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Fon_Tank_Max_Duration{69, "Fon_Tank_Max_Duration"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Fon_Unknown_Max_Duration{70, "Fon_Unknown_Max_Duration"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Flow_K_Hand{71, "Fon_Flow_K_Hand"};
inline constexpr Datapoint<float, Access::ReadWrite, Persistence::Nvs>
    Fon_Flow_K_Tank{72, "Fon_Flow_K_Tank"};
inline constexpr Datapoint<std::string, Access::ReadWrite, Persistence::Nvs>
    Network_SSID{73, "Network_SSID"};
inline constexpr Datapoint<std::string, Access::ReadWrite, Persistence::Nvs>
    Network_Password{74, "Network_Password"};
inline constexpr Datapoint<std::string, Access::ReadWrite, Persistence::Nvs>
    Network_Server{75, "Network_Server"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Network_Server_Port{76, "Network_Server_Port"};
inline constexpr Datapoint<bool, Access::ReadWrite, Persistence::Nvs>
    Network_DHCP{77, "Network_DHCP"};
inline constexpr Datapoint<std::string, Access::ReadWrite, Persistence::Nvs>
    Network_IP_Address{78, "Network_IP_Address"};
inline constexpr Datapoint<std::string, Access::ReadWrite, Persistence::Nvs>
    Network_Subnetmask{79, "Network_Subnetmask"};
inline constexpr Datapoint<std::string, Access::ReadWrite, Persistence::Nvs>
    Network_Gateway{80, "Network_Gateway"};
inline constexpr Datapoint<std::uint8_t, Access::ReadWrite, Persistence::Nvs>
    Net_PS_Override{81, "Net_PS_Override"};
inline constexpr Datapoint<bool, Access::ReadOnly, Persistence::Nvs>
    Backup_DHCP{82, "Backup_DHCP"};
inline constexpr Datapoint<std::string, Access::ReadOnly, Persistence::Nvs>
    Backup_IP_Address{83, "Backup_IP_Address"};
inline constexpr Datapoint<std::string, Access::ReadOnly, Persistence::Nvs>
    Backup_Subnetmask{84, "Backup_Subnetmask"};
inline constexpr Datapoint<std::string, Access::ReadOnly, Persistence::Nvs>
    Backup_Gateway{85, "Backup_Gateway"};
inline constexpr Datapoint<std::string, Access::ReadOnly, Persistence::Nvs>
    Backup_Server{86, "Backup_Server"};
inline constexpr Datapoint<std::uint16_t, Access::ReadOnly, Persistence::Nvs>
    Backup_Server_Port{87, "Backup_Server_Port"};
inline constexpr Datapoint<std::string, Access::ReadOnly, Persistence::Nvs>
    Backup_SSID{88, "Backup_SSID"};
inline constexpr Datapoint<std::string, Access::ReadOnly, Persistence::Nvs>
    Backup_Password{89, "Backup_Password"};
inline constexpr Datapoint<bool, Access::ReadWrite, Persistence::Nvs>
    Log_Enabled{90, "Log_Enabled"};
inline constexpr Datapoint<std::uint8_t, Access::ReadWrite, Persistence::Nvs>
    Log_Runtime_Level{91, "Log_Runtime_Level"};
inline constexpr Datapoint<std::uint8_t, Access::ReadWrite, Persistence::Nvs>
    Log_Flash_Level{92, "Log_Flash_Level"};
inline constexpr Datapoint<std::uint8_t, Access::ReadWrite, Persistence::Volatile>
    Network_Save{93, "Network_Save"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    Network_Trial_State{94, "Network_Trial_State"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Log_Next_Seq{95, "Log_Next_Seq"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Log_Dropped{96, "Log_Dropped"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Log_Dropped_Flash{97, "Log_Dropped_Flash"};
inline constexpr Datapoint<bool, Access::ReadOnly, Persistence::Volatile>
    Log_Prev_Boot_Available{98, "Log_Prev_Boot_Available"};
inline constexpr Datapoint<std::uint8_t, Access::ReadWrite, Persistence::Volatile>
    Log_Command{99, "Log_Command"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Pressure_Hist_Next_Seq{100, "Pressure_Hist_Next_Seq"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Pressure_Hist_Overwritten{101, "Pressure_Hist_Overwritten"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Pressure_Hist_Highwater{102, "Pressure_Hist_Highwater"};
inline constexpr Datapoint<bool, Access::ReadWrite, Persistence::Nvs>
    Can_Enabled{103, "Can_Enabled"};
inline constexpr Datapoint<std::uint8_t, Access::ReadWrite, Persistence::Nvs>
    Can_Node_Id{104, "Can_Node_Id"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Can_Bitrate{105, "Can_Bitrate"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Can_Heartbeat_Ms{106, "Can_Heartbeat_Ms"};
inline constexpr Datapoint<bool, Access::ReadWrite, Persistence::Volatile>
    Can_Loopback{107, "Can_Loopback"};
inline constexpr Datapoint<std::uint16_t, Access::ReadWrite, Persistence::Nvs>
    Can_Master_Timeout_Ms{108, "Can_Master_Timeout_Ms"};
inline constexpr Datapoint<bool, Access::ReadOnly, Persistence::Volatile>
    Can_Master_Active{109, "Can_Master_Active"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Can_Master_Age_S{110, "Can_Master_Age_S"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    Can_Nmt_State{111, "Can_Nmt_State"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Can_Sdo_Count{112, "Can_Sdo_Count"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Can_Pdo_Tx_Count{113, "Can_Pdo_Tx_Count"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Can_Pdo_Rx_Count{114, "Can_Pdo_Rx_Count"};
inline constexpr Datapoint<std::uint16_t, Access::ReadOnly, Persistence::Volatile>
    Can_Emcy_Count{115, "Can_Emcy_Count"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    Can_State{116, "Can_State"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Can_Rx_Frames{117, "Can_Rx_Frames"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Can_Tx_Frames{118, "Can_Tx_Frames"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Can_Bus_Errors{119, "Can_Bus_Errors"};
inline constexpr Datapoint<std::uint16_t, Access::ReadOnly, Persistence::Volatile>
    Can_Bus_Off_Count{120, "Can_Bus_Off_Count"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    System_WD_Last_Channel{121, "System_WD_Last_Channel"};
inline constexpr Datapoint<std::uint16_t, Access::ReadOnly, Persistence::Volatile>
    System_WD_Last_Checkpoint{122, "System_WD_Last_Checkpoint"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    System_WD_Reboot_Count{123, "System_WD_Reboot_Count"};
inline constexpr Datapoint<std::uint8_t, Access::ReadWrite, Persistence::Volatile>
    Script_Command{124, "Script_Command"};
inline constexpr Datapoint<std::uint8_t, Access::ReadOnly, Persistence::Volatile>
    Script_State{125, "Script_State"};
inline constexpr Datapoint<std::uint16_t, Access::ReadOnly, Persistence::Volatile>
    Script_Size{126, "Script_Size"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Script_CRC{127, "Script_CRC"};
inline constexpr Datapoint<std::string, Access::ReadOnly, Persistence::Volatile>
    Script_Error{128, "Script_Error"};
inline constexpr Datapoint<bool, Access::ReadWrite, Persistence::Nvs>
    Script_Autostart{129, "Script_Autostart"};
inline constexpr Datapoint<bool, Access::ReadWrite, Persistence::Nvs>
    Web_Enabled{130, "Web_Enabled"};
inline constexpr Datapoint<std::string, Access::ReadWrite, Persistence::Nvs>
    Web_User{131, "Web_User"};
inline constexpr Datapoint<std::string, Access::ReadWrite, Persistence::Nvs>
    Web_Password{132, "Web_Password"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Web_Auth_Failures{133, "Web_Auth_Failures"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Script_Tick_Count{134, "Script_Tick_Count"};
inline constexpr Datapoint<std::uint16_t, Access::ReadOnly, Persistence::Volatile>
    Script_Tick_Max_Ms{135, "Script_Tick_Max_Ms"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Script_Mem_Free{136, "Script_Mem_Free"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Script_Mem_Min_Free{137, "Script_Mem_Min_Free"};
inline constexpr Datapoint<std::uint32_t, Access::ReadOnly, Persistence::Volatile>
    Script_Stack_Free{138, "Script_Stack_Free"};

}  // namespace dp

}  // namespace fountainer
