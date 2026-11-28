package xyz.suonan.myfolder_sever.agent.model;

public enum AgentTaskState {
    CREATED,
    DISPATCHED,
    RECEIVED,
    WAITING_APPROVAL,
    ACCEPTED,
    RUNNING,
    SUCCEEDED,
    FAILED,
    CANCELLED,
    TIMED_OUT,
    REJECTED;

    public boolean terminal() {
        return this == SUCCEEDED || this == FAILED || this == CANCELLED
                || this == TIMED_OUT || this == REJECTED;
    }
}
