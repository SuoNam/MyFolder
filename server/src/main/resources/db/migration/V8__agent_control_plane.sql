CREATE TABLE IF NOT EXISTS `agent_profile` (
    `account_id` VARCHAR(128) NOT NULL,
    `device_id` VARCHAR(128) NOT NULL,
    `agent_version` VARCHAR(32) NOT NULL,
    `desktop_session_state` VARCHAR(32) NOT NULL DEFAULT 'UNKNOWN',
    `profile_json` JSON NOT NULL,
    `updated_at` TIMESTAMP(3) NOT NULL DEFAULT CURRENT_TIMESTAMP(3) ON UPDATE CURRENT_TIMESTAMP(3),
    PRIMARY KEY (`account_id`, `device_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;

CREATE TABLE IF NOT EXISTS `device_capability` (
    `account_id` VARCHAR(128) NOT NULL,
    `device_id` VARCHAR(128) NOT NULL,
    `capability` VARCHAR(128) NOT NULL,
    `capability_version` VARCHAR(32) NOT NULL,
    `available` BOOLEAN NOT NULL DEFAULT TRUE,
    `metadata_json` JSON NOT NULL,
    `updated_at` TIMESTAMP(3) NOT NULL DEFAULT CURRENT_TIMESTAMP(3) ON UPDATE CURRENT_TIMESTAMP(3),
    PRIMARY KEY (`account_id`, `device_id`, `capability`, `capability_version`),
    INDEX `idx_device_capability_device` (`account_id`, `device_id`, `available`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;

CREATE TABLE IF NOT EXISTS `authority_session` (
    `session_id` CHAR(36) NOT NULL,
    `account_id` VARCHAR(128) NOT NULL,
    `controller_type` VARCHAR(16) NOT NULL,
    `controller_id` VARCHAR(128) NOT NULL,
    `device_id` VARCHAR(128) NOT NULL,
    `preset` VARCHAR(24) NOT NULL,
    `harness_policy` VARCHAR(24) NOT NULL,
    `os_executor` VARCHAR(24) NOT NULL,
    `approval_policy` VARCHAR(24) NOT NULL,
    `lifetime` VARCHAR(32) NOT NULL,
    `status` VARCHAR(24) NOT NULL,
    `revocation_generation` BIGINT NOT NULL DEFAULT 0,
    `created_at` TIMESTAMP(3) NOT NULL,
    `expires_at` TIMESTAMP(3) NULL,
    `revoked_at` TIMESTAMP(3) NULL,
    PRIMARY KEY (`session_id`),
    INDEX `idx_authority_session_device` (`account_id`, `device_id`, `status`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;

CREATE TABLE IF NOT EXISTS `agent_task` (
    `task_id` CHAR(36) NOT NULL,
    `parent_task_id` CHAR(36) NULL,
    `attempt_no` INT NOT NULL DEFAULT 1,
    `account_id` VARCHAR(128) NOT NULL,
    `device_id` VARCHAR(128) NOT NULL,
    `idempotency_key` VARCHAR(128) NOT NULL,
    `trace_id` CHAR(32) NOT NULL,
    `capability` VARCHAR(128) NOT NULL,
    `capability_version` VARCHAR(32) NOT NULL,
    `risk_level` VARCHAR(16) NOT NULL,
    `approval_policy` VARCHAR(24) NOT NULL,
    `created_by_type` VARCHAR(16) NOT NULL,
    `created_by_id` VARCHAR(128) NOT NULL,
    `state` VARCHAR(32) NOT NULL,
    `payload_json` JSON NOT NULL,
    `envelope_json` JSON NULL,
    `result_json` JSON NULL,
    `error_code` VARCHAR(96) NULL,
    `error_message` VARCHAR(2048) NULL,
    `deadline` TIMESTAMP(3) NOT NULL,
    `lease_owner` VARCHAR(128) NULL,
    `lease_expires_at` TIMESTAMP(3) NULL,
    `created_at` TIMESTAMP(3) NOT NULL,
    `updated_at` TIMESTAMP(3) NOT NULL,
    PRIMARY KEY (`task_id`),
    UNIQUE KEY `uk_agent_task_idempotency` (`account_id`, `device_id`, `capability`, `idempotency_key`),
    INDEX `idx_agent_task_device_state` (`account_id`, `device_id`, `state`, `created_at`),
    INDEX `idx_agent_task_account_created` (`account_id`, `created_at`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;

CREATE TABLE IF NOT EXISTS `agent_task_event` (
    `event_id` CHAR(36) NOT NULL,
    `task_id` CHAR(36) NOT NULL,
    `sequence_no` BIGINT NOT NULL,
    `trace_id` CHAR(32) NOT NULL,
    `event_type` VARCHAR(32) NOT NULL,
    `state` VARCHAR(32) NOT NULL,
    `actor_type` VARCHAR(16) NOT NULL,
    `actor_id` VARCHAR(128) NOT NULL,
    `code` VARCHAR(96) NULL,
    `message` VARCHAR(2048) NULL,
    `data_json` JSON NOT NULL,
    `created_at` TIMESTAMP(3) NOT NULL,
    PRIMARY KEY (`event_id`),
    UNIQUE KEY `uk_agent_task_event_sequence` (`task_id`, `sequence_no`),
    INDEX `idx_agent_task_event_task` (`task_id`, `created_at`),
    CONSTRAINT `fk_agent_task_event_task` FOREIGN KEY (`task_id`) REFERENCES `agent_task` (`task_id`) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;

CREATE TABLE IF NOT EXISTS `agent_audit_log` (
    `audit_id` CHAR(36) NOT NULL,
    `account_id` VARCHAR(128) NOT NULL,
    `device_id` VARCHAR(128) NOT NULL,
    `task_id` CHAR(36) NULL,
    `authority_session_id` CHAR(36) NULL,
    `action` VARCHAR(128) NOT NULL,
    `outcome` VARCHAR(32) NOT NULL,
    `details_json` JSON NOT NULL,
    `created_at` TIMESTAMP(3) NOT NULL,
    PRIMARY KEY (`audit_id`),
    INDEX `idx_agent_audit_account_created` (`account_id`, `created_at`),
    INDEX `idx_agent_audit_task` (`task_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;
