CREATE TABLE IF NOT EXISTS `device_perception_report` (
    `account_id` VARCHAR(128) NOT NULL,
    `device_id` VARCHAR(128) NOT NULL,
    `stream_id` CHAR(36) NOT NULL DEFAULT '',
    `revision` BIGINT NOT NULL DEFAULT 0,
    `report_id` CHAR(36) NOT NULL DEFAULT '',
    `frame_hash` CHAR(64) NOT NULL DEFAULT '',
    `snapshot_json` JSON NOT NULL,
    `updated_at` TIMESTAMP(3) NOT NULL DEFAULT CURRENT_TIMESTAMP(3),
    PRIMARY KEY (`account_id`, `device_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;
