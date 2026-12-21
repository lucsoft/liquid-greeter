#include "pam-method.h"

#include <security/pam_ext.h>
#include <security/pam_modules.h>
#include <stdlib.h>
#include <string.h>

PAM_EXTERN int pam_sm_authenticate(pam_handle_t *pamh, int flags, int argc, const char **argv) {
    (void)flags;
    (void)argc;
    (void)argv;
    char *method = NULL;
    int status = pam_prompt(pamh, PAM_PROMPT_ECHO_ON, &method, LIQUID_METHOD_PROMPT);
    if (status == PAM_SUCCESS) {
        if (method && strcmp(method, "pin") == 0) status = PAM_SUCCESS;
        else if (method && strcmp(method, "password") == 0) status = PAM_IGNORE;
        else status = PAM_AUTH_ERR;
    }
    free(method);
    return status;
}

PAM_EXTERN int pam_sm_setcred(pam_handle_t *pamh, int flags, int argc, const char **argv) {
    (void)pamh;
    (void)flags;
    (void)argc;
    (void)argv;
    return PAM_SUCCESS;
}
