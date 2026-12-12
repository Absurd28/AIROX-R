# The operator's answer to a ConfirmRequest (topic /confirm/reply).

string<=32 id                     # the request's id
bool approved
string<=48 reason                 # "approved", "declined", "timeout", "not-allowed"
SignedConfirmation confirmation   # the signed token when approved; empty otherwise
